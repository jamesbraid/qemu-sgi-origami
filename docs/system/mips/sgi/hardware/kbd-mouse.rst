.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-kbd-mouse:

============================================
Indigo keyboard and mouse: serial input
============================================

Used in :ref:`sgi-ip20` and :ref:`sgi-ip12`, on the first controller of each
Indigo.

.. seealso::

   Platform pages: :ref:`sgi-ip20`, :ref:`sgi-ip12`. Related parts: :doc:`z85c30`, whose
   channels carry both devices, and :doc:`int2`, which takes the interrupt.

The Indigo's keyboard and mouse are serial devices, not PS/2. The keyboard
sits on channel A and the mouse on channel B of the first
:doc:`z85c30` controller. Each sends bytes without being asked, and the host
sends the keyboard single control bytes and the mouse nothing. QEMU models
both as character devices that the machine attaches to those channels
(``chardev-sgi-kbd`` and ``chardev-sgi-mouse`` in ``hw/input/sgi-kbd-mouse.c``).
They take their input from the host's keyboard and pointer, and keep their
protocol in a Rust crate, ``rust/hw/mips/sgi-kbd-mouse``.

Facts are rated as described in :ref:`sgi-ratings`. No keyboard or mouse was
measured. A fact the shipped reference pages keyboard(7) and mouse(7) state is
*established*; what only drivers and firmware rely on is a *software
expectation*.

.. _sgi-kbd-mouse-sources:

Sources
=======

- The reference pages keyboard(7) and mouse(7), as shipped in the IRIX 6.5
  base installation: the electrical interface, the key numbers and legends,
  the control bytes, the auto-repeat figures and the mouse packet.
- Public drivers: NetBSD ``sgimips`` keyboard driver, :src:`netbsd
  sys/arch/sgimips/dev/zs_kbd.c`, mouse driver, :src:`netbsd
  sys/arch/sgimips/dev/zs_ms.c`, and key table, :src:`netbsd
  sys/arch/sgimips/dev/wskbdmap_sgi.c`; the OpenBSD ``sgi`` port's serial
  keyboard driver, :src:`openbsd-sgi sys/arch/sgi/hpc/z8530kbd.c`.
- The stock :term:`PROM` 4.0.5D, :src:`ip20-prom-4.0.5`: its keyboard configuration
  at ``0xbfc18b84``, layout selection at ``0xbfc191a8``, key translation at
  ``0xbfc18ec8``, mouse byte handler at ``0xbfc194a8`` and US key map at
  ``0xbfc4f794``, and the IRIX 6.5 IP20 keyboard and mouse drivers as
  analysed in the reverse-engineering notes.
- The notes: ``platforms/ip20/keyboard-mouse.md`` at commit
  ``32b4e91b11821530a91bca791a0477aaab0b21ba`` and
  ``platforms/ip20/serial.md`` at commit
  ``294a739c147b577ce7eccc9b27f4612ccb10b011`` of the chips repository,
  which compare the shipped pages, the drivers and both PROM images.

.. _sgi-kbd-mouse-wiring:

Wiring and line format
======================

The keyboard is channel A and the mouse channel B of the first controller, the
block at ``0x1fb80d00`` (*software expectation*, :doc:`z85c30`;
:re:`chips
platforms/ip20/serial.md#chips-channels-and-ports-established @54384fb55f09;
software expectation; software`). The keyboard
line is 600 baud, eight data bits, odd parity and one stop bit; the mouse line
is 4800 baud, eight data bits, no parity and one stop bit (the mouse's
line from mouse(7), *established*; :re:`chips
platforms/ip20/keyboard-mouse.md#mouse @54384fb55f09;
established; spec page`; the keyboard's a *software expectation*,
since NetBSD programs the same and the PROM's time constants give these
speeds; :re:`chips
platforms/ip20/serial.md#keyboard-port-1 @54384fb55f09;
software expectation; software`). The Z85C30 model does not check how the guest programmed
parity or speed, and it delivers a byte as soon as the controller has room,
not after the byte's time on the line (*approximation*, :ref:`z85c30-clock`). A byte the guest
writes to the mouse channel is dropped and logged once with ``-d unimp``
(*approximation*: no source describes a command the mouse takes).
A guest that sets the controller up differently still receives the bytes.
RTS on channel A, which the PROM toggles, may power the keyboard (*inferred*;
:re:`chips
platforms/ip20/serial.md#keyboard-port-1 @54384fb55f09;
inferred; software`);
the model ignores it.

The R3000 Indigo has the same devices at the same addresses and on the same
interrupt bit (:ref:`sgi-ip12-keyboard`;
:re:`chips
platforms/ip12/keyboard-mouse.md#which-chip-which-channels @54384fb55f09;
software expectation; software`), and the machine attaches the same two
character devices.

The model's two devices exist from power-on with ids ``sgi-indigo-kbd`` and
``sgi-indigo-mouse`` under ``/chardevs``. The first controller's ``chrA`` and
``chrB`` properties name them, so no ``-serial`` line reaches those channels.

.. _sgi-kbd-mouse-keys:

Keyboard to the host
====================

The keyboard sends one byte for each key transition, with no framing: bit 7
clear is a press, bit 7 set a release, and bits 6:0 are the key number
(*established*, keyboard(7); :re:`chips
platforms/ip20/keyboard-mouse.md#keyboard-to-host @54384fb55f09;
established; spec page`). Numbers run from 0 to 110 in the order of
NetBSD's key table and the PROM's US map (*software expectation*;
:re:`chips
platforms/ip20/keyboard-mouse.md#keyboard-to-host @54384fb55f09;
software expectation; software`). Key 110 is
the international ``<`` ``>`` key of the other layouts and shares ``0x6e`` with
the configuration reply; OpenBSD's driver says a US keyboard never sends it
(*software expectation*; :re:`chips
platforms/ip20/keyboard-mouse.md#keyboard-to-host @54384fb55f09;
software expectation; software`), so the model never does.
The model maps the host's key codes to the numbers of the same US legend
(Q is 9, Return 50, the keypad ``1`` 57, F1 86, Num Lock 106). Nine keys of the
table are reserved or absent in NetBSD's table (Break, Setup, No Scroll, Line
Feed and the five keypad ``PF`` and comma keys); no host key maps to them.
Both ``Print`` and ``SysRq`` map to Print Screen, number 98.

A key that is already down sends nothing when pressed again, and a key that is
up sends nothing when released (*approximation*: a keyboard cannot send either).
The driver drops a byte equal to the one before it (*software expectation*;
:re:`chips
platforms/ip20/keyboard-mouse.md#keyboard-to-host @54384fb55f09;
software expectation; software`), so
a model that sent two equal press bytes would lose the second event.

.. _sgi-kbd-mouse-control:

Control bytes to the keyboard
=============================

The host sends one byte at a time, and bit 0 chooses the group
(*established*, keyboard(7); :re:`chips
platforms/ip20/keyboard-mouse.md#host-to-keyboard-control-bytes @54384fb55f09;
established; spec page`; NetBSD resends one of each as a pair, the PROM
sends single bytes, a *software expectation*; :re:`chips
platforms/ip20/keyboard-mouse.md#host-to-keyboard-control-bytes @54384fb55f09;
software expectation; software`).

.. list-table::
   :header-rows: 1

   * - Bit
     - Bit 0 clear
     - Bit 0 set
   * - 1
     - short beep, 200 ms
     - complement of lamps ds1 and ds2
   * - 2
     - long beep, 1000 ms
     - Scroll Lock lamp
   * - 3
     - key click off
     - lamp L1
   * - 4
     - send the configuration reply
     - lamp L2
   * - 5
     - Num Lock lamp
     - lamp L3
   * - 6
     - Caps Lock lamp
     - lamp L4
   * - 7
     - hardware auto-repeat on
     - unused

The lamp, click and repeat bits are levels: the keyboard keeps the last byte of
each group. The two beep bits and the request bit act once. The model counts
each beep and plays nothing (*approximation*). The effect of group 1 bit 1 is
*unknown*; the model stores it and shows nothing. The model keeps lamps L1 to
L4 as bits that a test reads; whether a given keyboard has them is *unknown*.

.. _sgi-kbd-mouse-reset:

Configuration request
=====================

A host that sends ``0x10`` gets two bytes back, ``0x6e`` and an eight-bit DIP
switch value (*established*, keyboard(7); :re:`chips
platforms/ip20/keyboard-mouse.md#reset-handshake-and-power-up @54384fb55f09;
established; spec page`). The PROM and IRIX take a value below 16
as the layout; with 16 or more the PROM counts the keyboard found and leaves
the layout alone, and the IRIX console retries (*software expectation*;
:re:`chips
platforms/ip20/keyboard-mouse.md#reset-handshake-and-power-up @54384fb55f09;
software expectation; software`). ``0`` is the
US layout (*software expectation*, the PROM's layout table at ``0xbfc50214``;
:re:`chips
platforms/ip20/keyboard-mouse.md#layout-ids-the-byte-after-0x6e @54384fb55f09;
software expectation; software`).
The model answers ``0x6e``, ``0x00`` by default. An older keyboard answers
``0xaa`` alone and is taken as an older model (*software expectation* from the
PROM and the IRIX console; :re:`chips
platforms/ip20/keyboard-mouse.md#reset-handshake-and-power-up @54384fb55f09;
software expectation; software`; which hardware does this is *unknown*), and the
model does so when its ``legacy`` property is set. What a keyboard sends at power-up is *unknown*; the
model sends nothing until it is asked.

The PROM sends ``0x10`` and reads ``0x6e`` and the layout; it then lights the
lamps in turn and finishes with ``0x82``, auto-repeat on with a short beep, the
first time and ``0x80`` after (*software expectation*;
:re:`chips
platforms/ip20/keyboard-mouse.md#reset-handshake-and-power-up @54384fb55f09;
software expectation; software`). The IRIX
console sends ``0x10``, retries up to five times, then sends ``0x80`` after a
layout and ``0x00`` after ``0xaa``. The IRIX streams driver starts with ``0x00``
and ``0x01`` and repeats keys on a host timer (*software expectation*;
:re:`chips
platforms/ip20/serial.md#keyboard-port-1 @54384fb55f09;
software expectation; software`).

.. _sgi-kbd-mouse-repeat:

Auto-repeat
===========

With bit 7 of a group-0 byte set, a held key repeats after 650 ms and then 28
times a second (*established*, keyboard(7); NetBSD's comment agrees;
:re:`chips
platforms/ip20/keyboard-mouse.md#typematic-repeat @54384fb55f09;
established; spec page`). keyboard(7)
leaves Esc, Tab, Keypad Enter, the shift, control, alt and lock keys, Print
Screen, Pause, Insert, Home, End and the two page keys out of the repeat
(*established*). How a repeat looks on the wire is *unknown*; the model sends
the key's press byte again (*inferred*; :re:`chips
platforms/ip20/keyboard-mouse.md#typematic-repeat @54384fb55f09;
unknown; spec page`). The model repeats the last key
pressed, stops when it is released or another key goes down, and runs the timer
on the virtual clock (*approximation*: the delay and period are rounded to
nanoseconds). Auto-repeat is off after reset, and a group-0 byte with bit 7
clear stops a repeat under way.

.. _sgi-kbd-mouse-mouse:

Mouse
=====

The mouse sends a five-byte packet when its position or a button changes
(*established*, mouse(7); :re:`chips
platforms/ip20/keyboard-mouse.md#mouse @54384fb55f09;
established; spec page`): a sync byte ``10000LMR`` with bit 2 the left, bit 1 the
middle and bit 0 the right button, **0 meaning pressed**, then X1, Y1, X2 and
Y2 as signed bytes. Right and up are positive. The host adds the two samples of
each axis. NetBSD does not negate Y, the IRIX driver does, and the PROM negates
and doubles both (:re:`chips
platforms/ip20/keyboard-mouse.md#mouse @54384fb55f09;
software expectation; software`). The model sends one count for each count of host motion, so
the guest's pointer scaling is its own (*approximation*).

The IRIX driver and the PROM restart a packet at any byte whose top five bits
are ``10000``, so the model keeps each sample between -120 and 127 and splits a
larger move across samples and packets (*inferred*; :re:`chips
platforms/ip20/keyboard-mouse.md#mouse @54384fb55f09;
inferred; software`). The mouse's resolution and
rate are *unknown*. The model sends a packet at most once in 10.4 ms, the
packet's time on the line at 4800 baud, and adds up the motion in between
(*approximation*). A buttons-only change sends a packet with zero motion. The
host's up-and-down axis is inverted, so a pointer moving down sends a
negative Y.

.. _sgi-kbd-mouse-limits:

Reset, migration and model limits
=================================

A machine reset returns both devices to power-on: keyboard queue, lamps,
auto-repeat and held key cleared, mouse motion and buttons cleared
(*approximation*; what a real keyboard does on a reset line is *unknown*). The
devices' state is not migrated, because a character device is not part of the
device state: after a migration the lamps and any held key are lost, and the
guest's own controller state is kept (*approximation*). A byte the controller
cannot take waits in the device. The keyboard holds 64 and drops the rest
(*approximation*, the real buffer is *unknown*), and the mouse holds one packet
and adds up motion.

- No audio plays for the beeps and no lamp is drawn.
- The line's byte time, parity and framing errors are not modelled.
- Layouts other than the DIP value are the guest's concern: the host's key
  codes are always translated to the US numbers.

.. _sgi-kbd-mouse-tests:

Tests
=====

``tests/qtest/sgi-kbd-mouse-test.c`` runs the ``indigo`` machine with a
stand-in PROM and reads the controller's ports: the reply to ``0x10`` for a DIP
value and for the older keyboard, press and release bytes, the same key pressed
twice, the numbers of 43 keys across the keyboard, the beep and
lamp bytes through the device's properties, the repeat after the delay and at the
period and its stop on a release or a bit-7 clear, the mouse sync byte for each
of the eight button states, signed deltas, a large move split into packets that
never contain a sync pattern, one packet at most for each line time, and a
full controller holding bytes back until it has room. The Rust crate's own
tests cover the same state machines without a machine.
