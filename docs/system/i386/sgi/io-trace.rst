.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-visws-io-trace:

========================================================
Access log: what software asks of the Visual Workstation
========================================================

Used in the SGI Visual Workstation 320 and 540 (:ref:`sgi-visws-board`).

The machines can write a log of what the guest asks of the board: port
reads and writes, reads and writes of the board's device memory and the
local APIC, and each change of an interrupt line that reaches the Cobalt
interrupt controller. Two runs of two hardware abstraction layers on the
same kernel and the same scripted scenario can then be compared by what each
asked of the hardware. The log is a model feature, not hardware: it
describes the requests the model received and shows nothing about how the
hardware answers them. A match between two logs raises a claim about a
register to *software expectation* and no further (the rating words are on
:ref:`sgi-ratings`).

Turning it on
=============

``-machine io-trace=FILE`` writes the log to ``FILE``, which is created
anew. Without the property nothing is mapped differently and the log costs
nothing. ``-machine io-trace-apertures=on`` adds the rendering engine's bulk
apertures (the pool, the front buffer, the two overlays and the pool flush
window), which the display driver writes constantly and which a comparison
of hardware abstraction layers has no use for; they are off by default.

The log is flushed when the machine stops and when QEMU exits.

Format
======

The file is text. A line that starts with ``#`` is a header line:

``# visws-io-trace 1 machine=visws320``
    The format version and the machine type.

``# fields: virtual-ns cpu kind addr size value [extra]``
    The columns of a record.

``# tap port|mem BASE SIZE NAME``
    One for each region the log watches, written when the machine is built.
    ``port`` is the I/O space, which one forwarder covers whole, as
    ``0x0 0x10000 io``. ``mem`` is the physical address space.

Every other line is a record of single-space-separated fields:

``virtual-ns``
    ``QEMU_CLOCK_VIRTUAL`` in nanoseconds, in decimal. It follows the host
    clock unless the machine runs with ``-icount``, when it follows the
    guest's instruction count and two runs of the same guest agree.

``cpu``
    The index of the processor that made the access, in decimal, or ``-1``
    when no processor did: a device's own request, such as a message the
    Cobalt interrupt controller sends to the APIC, or a qtest's access.

``kind``
    One of the kinds below.

``addr``
    The port, the physical address, or for an interrupt line the line
    number, in hexadecimal.

``size``
    The access width in bytes, in decimal. Zero for an interrupt line.

``value``
    In hexadecimal: the value written, the value the read returned, or for an
    interrupt line the new level.

``extra``
    Zero or more ``name`` or ``key=value`` words. For ``IOR``, ``IOW``, ``MR``
    and ``MW`` the first is the name of the region that was mapped (``io``
    for any port) or ``unclaimed`` for an address nothing maps, and
    ``err=N`` follows when the access to the region failed with the
    transaction result ``N``.

.. list-table::
   :header-rows: 1
   :widths: 12 88

   * - Kind
     - Meaning
   * - ``IOR``, ``IOW``
     - A port read or write. ``addr`` is the port.
   * - ``MR``, ``MW``
     - A read or write of device memory or of the local APIC page. ``addr``
       is the physical address. A write to the local APIC page that
       starts a start-up or inter-processor interrupt is a ``MW`` to
       ``0xfee00300``.
   * - ``IRQ+``, ``IRQ-``
     - An interrupt line goes up or down. ``addr`` is the line, ``extra``
       names the group: ``cobalt`` (the Cobalt interrupt controller's
       entries, 0 to 29), ``lithium`` (the entries the PIIX4's 8259 output
       and its two IDE interrupts drive on the Lithium bridge) or ``isa``
       (the Super I/O's lines into the PIIX4's 8259 pair). Only a change of
       level is logged; a device that restates a quiet line adds nothing.
   * - ``DLV``
     - A device writes a message to the local APIC page, as the Cobalt
       interrupt controller does to deliver an entry. ``extra`` gives
       ``dest=``, ``vec=`` and ``mode=`` decoded from the address and data;
       the message is in ``addr`` and ``value``. Where this is a
       processor's own write it is a ``MW``.
   * - ``TSC``
     - The processor's time-stamp counter in ``value``, written before the
       first record of each processor and then at most once per millisecond
       of virtual time, so a run's virtual clock and its counters can be
       lined up.

Order
-----

Records are written in the order the model runs the accesses, one at a time.
A write is logged before the model acts on it, so the interrupt it causes
follows it. A read is logged when it completes, so an interrupt it clears
comes first. A record in another processor's stream can fall between two
records of one processor only where the machine runs them on one thread,
which is its default (the machine sets ``thread=single`` for TCG).

What the log sees
=================

All accesses go through the same path the unlogged machine uses. Each
watched region is mapped behind a forwarder that writes the record and then
repeats the access, with its width, address and transaction attributes, on
the region it hides, so the device sees what it saw before. The ports are
the exception in shape and not in effect: bridge A's and bridge B's windows
and the Lithium configuration ports sit in one container behind a single
forwarder, because a forwarder per window would hide what shows through a
window's gaps. A gap in the log's view reads as ones, the same as the
machine's unclaimed-address behaviour.

The qtest ``sgi-visws-io-trace-test`` runs a real-mode flash image that makes
the same eighteen accesses with and without the log and requires the same
answers, that each access is in the log, and that a line held up twice logs
once.

What the log does not see
=========================

Each of these needs a hook in a core QEMU file, which the machine's files do
not touch, or is not an access at all:

- The 8259's interrupt acknowledge cycle and the vector it returns: the
  processor takes it without a memory or port access. The raise and the
  lowering of the interrupt line and the Cobalt delivery message are logged;
  which vector a processor ran is not.
- The local APIC timer's own interrupts, and an inter-processor interrupt
  at its destination. The write that sends one is logged.
- The 8254's output edge. The edge reaches the log only as a change of the
  8259's output line.
- RAM, including DMA by the IDE, USB, display and engine devices, and the
  flash chip's programming commands (the flash is mapped as a ROM device and
  its reads are not device accesses).
- Under KVM only what the kernel leaves to user space is visible. The log is
  meant for TCG.
- Accesses a device makes to another device's registers, other than the
  Cobalt messages to the APIC page, do not pass the forwarders.

Measurements
============

**Cost.** Windows NT 4.0 (the archived colour-icon disk, PROM 1.1005, TCG, no
``-icount``) takes 86 and 65 CPU seconds of the QEMU process from power-on to
the logon prompt without the log and 66 and 64 with it. The difference is
inside the spread between runs of one configuration, and the logs hold 13.8
and 14.6 million records (485 and 513 MB). Both logged runs used a build
whose record writer allocated twice per record; the rewrite was measured
only in the ``-icount`` run below. The cost shows
where the guest makes accesses at full speed. The PROM's start-up diagnostics
under ``-icount shift=2,sleep=off``, which skips idle time, take 49 CPU
seconds to the first prompt without the log and 168 with it, for a 7.0 GB
log of about 140 million records (counted from the line length of a shorter
run), which is about 0.8 microseconds a record, measured on the model.

**Determinism.** Under ``-icount shift=2,sleep=off``, a fixed ``-rtc base=...,clock=vm``
and no input, two runs of the PROM wrote logs that are byte for byte the same
over the 22.3 million records of the shorter one (``cmp``), virtual
nanoseconds and time-stamp counters included. Without ``-icount`` and with one
keystroke sent at the PROM prompt, two Windows NT 4.0 boots to the logon
prompt differ. The first difference in the processor 0 streams is a read of
the Cobalt memory controller's delay counter (``0xc6000010``) at record 357,
whose value follows the clock. With clock registers' values ignored the
streams differ at record 838 in the number of reads of a wait loop, and with
those reads folded, at record 2,998, where the CMOS clock writes carry the
host's time of day. The comparison stops at the first difference of a
processor, so how far the rest agrees is not known. The order in which device
records (processor ``-1``) fall among the processor's own differs from record
23. ``visws-io-trace.py compare`` folds wait loops and ignores the clock
registers it lists; it does not cover the host's time of day or the order of
device records. A scenario can be compared exactly when it runs under
``-icount`` with a fixed RTC and no timed input. Any other needs those
allowed-difference rules.

Model limits
============

- The log has no program counter and no instruction count, so records cannot
  be tied to an instruction of the guest. With ``-icount`` the virtual clock
  stands for the instruction count.
- ``virtual-ns`` and the time-stamp counter follow the host clock without
  ``-icount``, and two runs differ in them. The values the guest reads from
  the 8254, port ``0x61``, the CMOS clock's seconds, the Cobalt timer, the
  retrace latch and the local APIC timer count follow it as well.
- A processor index is the QEMU index, which is the order the machine
  creates them in, not an APIC identifier.
- The log is large: a Windows NT 4.0 boot to the logon prompt writes about
  500 MB (about 14 million records), most of it task-priority writes and reads of the local APIC.
  ``scripts/visws-io-trace.py`` converts a log, counts it and compares two.

Tests
=====

``tests/qtest/sgi-visws-io-trace-test.c`` covers the answers with and
without the log, the records of known accesses, an unclaimed address and a
repeated interrupt level. ``scripts/tests/test_visws_io_trace.py`` covers the
converter.
