.. SPDX-License-Identifier: BSD-3-Clause

IA-64 CPU import
================

The target comes from `syunnPC/qemu-system-ia64`_ at
``cf190a5bdfdcec0c2a194d3b9a207ee27c1b6381``. Its original
GPL-2.0-or-later notices are retained. The decoder differs only by provenance
comments. The runtime is adapted to maintained QEMU and registered as
``ia64-softmmu``. A platform that supplies the SHub and a PROM image runs
the stock SN2 PROM and a SLES 9 kernel on it; this is not complete CPU, IA-32
or authentic-firmware qualification.

.. _syunnPC/qemu-system-ia64: https://github.com/syunnPC/qemu-system-ia64/tree/cf190a5bdfdcec0c2a194d3b9a207ee27c1b6381

Maintaining the import
----------------------

Keep the donor's original commits rather than a second source copy or a
maintained file manifest. Fetch the pinned history without merging its QEMU
tree::

    git fetch --no-tags https://github.com/syunnPC/qemu-system-ia64.git \
      cf190a5bdfdcec0c2a194d3b9a207ee27c1b6381:refs/remotes/syunn/ia64-import-base

Git supplies the actual import inventory and local changes::

    git log --oneline -- target/ia64 tests/unit/test-ia64-decode.c
    git diff --name-status refs/remotes/syunn/ia64-import-base HEAD -- target/ia64
    git diff refs/remotes/syunn/ia64-import-base HEAD -- \
      target/ia64/decoder.c target/ia64/decoder.h target/ia64/decode

The first diff also lists intentionally unimported target files as deletions.
For an update, fetch the candidate to a different ref, compare the two donor
revisions for the imported paths, and apply only the relevant changes to the
maintained sources. Keep the original notices and update the pin and divergence
rationale here in the same tested commit. Do not merge the donor's boards,
firmware or shared QEMU snapshots. Future donors need the same independent
instruction tests, not a provider framework.

Independent test evidence
-------------------------

``tests/unit/test-ia64-decode.c`` constructs encodings from Intel's
*IA-64 Architecture Software Developer's Manual*, volume 3, revision 1.1,
July 2000, document 245319-002 (`retained public PDF`_). Its SHA256 is
``b76a36be99260eee7d8d61b1a34aaf0770f984890b285257b6b4800b5fca52f4``.
Printed pages differ from PDF page indexes by 264 in chapter 4 and by 20 in
chapter 2.

.. _retained public PDF: https://refspecs.linuxbase.org/IA64-softdevman-vol3.pdf

The tests cover:

* Bundle slot extraction, including the slot crossing the 64-bit boundary:
  figure 4-1, printed p. 4-1 (PDF 265).
* Defined/reserved template codes and execution unit mapping: table 4-2,
  printed p. 4-2 (PDF 266). Stop positions are not asserted.
* A1 register operands and the optional one, A4 signed immediate formation:
  printed pp. 4-9, 4-10 and 4-79 (PDF 273, 274 and 343). All 14-bit immediate
  values are checked in both the M and I units.
* B1 conditional branch displacement: printed pp. 4-63 and 4-80 (PDF 327 and
  344), including the signed limits and the factor of 16.
* BREAK forms I19, M37, B9 and F15: printed pp. 4-28, 4-55, 4-67 and 4-76
  (PDF 292, 319, 331 and 340). Printed p. 2-17 (PDF 37) specifies that B-unit
  BREAK ignores its immediate. Values formerly used by donor firmware portals
  still decode as BREAK; this does not test their eventual exception delivery.

The test is registered in Meson's ``unit`` and ``sgi-unit`` suites. A configured
build can run it with ``meson test -C build test-ia64-decode``. Use the project's
container build/test tooling when available.

Runtime adaptation and limits
-----------------------------

``tests/qtest/ia64-cpu-test.c`` runs small hand-assembled programs on the none
machine through the loader and qtest interfaces. They cover instruction
semantics, exceptions and interruptions (a real guest handler records IIP, IIM
and IPSR.ri), the register stack, the ALAT, the interval timer, two-processor
programs, the PAL's reserved words and the cache-array port. Expected state
and encodings come from Intel 245318-002 and 245319-002. The Altix 350 machine
page lists what each estimate rests on. ``tests/functional/ia64`` boots the
stock PROM when ``ALTIX350_PROM`` names an image.

The runtime adaptations are:

* Full-address debug translation uses the current callback and debug attributes.
* Per-page speculation and memory attributes live in a table in the CPU, not
  in core TLB state. Speculative loads always take the full qualification.
  Ordinary maintained flushes replace donor host jump-cache retention, without
  purging target-owned instruction mappings.
* No IA-32 execution exists, and nothing under ``target/i386`` is changed or
  compiled in. ``br.ia`` without the MSR 1225 service and ``rfi`` with
  ``ipsr.is`` set checkstop the CPU and report the PC. IA-32 is a separate later
  change with its own plan.
* The ALAT is a 32-entry table keyed by register and physical address bits
  19:0, with the replacement order in the Itanium 2 reference manual 5.1.1
  (same register, first invalid entry, then an approximate FIFO).
* Store-then-load ordering of UC and UCE pages is not enforced beyond what
  TCG gives every guest access (*unknown*; no machine maps UC RAM yet, and
  MMIO already runs in program order). The target adds nothing to core TLB
  code; per-page speculation and memory-attribute bytes live in a table in
  the CPU, and speculative loads always take the full qualification path.
* Built-in PAL, FPSWA and firmware-assist dispatch, synthetic identity mappings,
  boot-info reset, firmware debug state, unaligned emulation and bare-loader
  exception suppression are removed. No donor virtual-PC ABI header is needed.
  PAL-based MCA/PMI delivery checkstops explicitly until its hardware entry
  mechanism is implemented; it does not invoke an in-process SAL handler.
* A pending INIT with ``psr.mc`` clear parks the CPU: it is accepted and
  halted, and stays halted whatever interrupts arrive, until a reset clears
  the ``parked`` flag (*approximation*; the flag is not migrated). Hardware
  enters PALE_INIT, at ``0xffffffa0`` (*inferred* from the neighbouring
  ``0xffffffb0`` reset entry; no held document states it), and the SAL INIT
  handler decides what happens next. None of that is modelled, so no OS INIT
  handler (crash dump, NMI button) can run, and the state PAL leaves at entry
  is *unknown*. The stock PROM sends INIT to every other processor just
  before it asks the controller for a system reset (*software expectation*:
  chips ``devices/shub/interrupts.md`` at ``2043fd65``), so parking is the
  same outcome until that reset.

The qtest programs supply their own PC. The ``0xffffffb0`` reset entry, used
for the Madison and the Montecito-class types, is an explicitly inferred
diagnostic choice; initial register/PSR state remains
unqualified. ``0xfffffff0`` is the IA-32 reset code location (Intel
245318-002 section 11.1.6). MSR indices 0 to 2047 are stored; an unknown
write is logged and stored, an unknown read is logged and returns the last
value written, or zero. An index of 2048 or more reads zero and drops the
write, because the stock PAL uses one and goes on (inferred: the SDM lists no
``msr`` register file). These diagnostic
assumptions are not hardware support. ``ia64_unimplemented_msr`` traces every
access. A bus error or any access the CPU cannot complete checkstops the CPU
and reports a guest panic; ``-action panic=pause|shutdown|none`` chooses what
the VM does. The CPU is unmigratable.

``cpuid[2]`` reads 0: no serial number is modelled (*approximation*). The
shipped Altix PROMs compare it with ``0xaeeeeeee8badbeef``, which the chips notes
call a simulator marker, and take a different path when it matches: the SHub 2
image sends no L1 request and skips the export check, and the SHub 1 image skips
a node set-up routine and scales the real-time clock by 128 (*software
expectation*; chips ``devices/shub/shub2.md`` and ``devices/shub/prom-reset.md``
at ``f3955d44fb60``, read at that revision on the forge). No processor may
report that value; ``tests/qtest/ia64-cpu-test.c`` pins it.

No firmware bytes are part of this target. The Madison model and the
Montecito-class models (family ``0x20``: ``montecito-9050`` and
``montvale-9140n``) do, however, know what the stock firmware looks for, as a
modelling approximation and not as hardware behaviour. For the Madison:

* ``ia64_madison_msr_read`` (``arch/system.c``) returns values that the PAL
  checks for, such as a completion bit in MSR 1212 and the L3 way mask in MSR
  1536. Hardware contents of these registers are *unknown*.
* MSR 1559 bits 21:19 (the processor's slice) are built to match what the
  SHub 2 SAL undoes when it writes ``cr.lid``.
* With MSR 1225 set to 4, ``br.ia`` (``arch/rse.c``) acts as a firmware
  service call. With ``r5`` 0 it reports a table load as done (``r1`` 0)
  without applying the table.

The Montecito-class types differ from the Madison in these ways. The Madison
keeps plain storage for the MSRs in the first item:

* Values and handshakes for the PALs' waits: MSR 432 (a read takes a thread
  lock), MSR 684 (bits 11:8 read 10), MSR 755 (bit 16 reads 0), MSR 1163 (the
  virtual clock), MSR 1166 (bit 0 reads 1), MSR 1176 (bit 17 reads 1, bits
  20:19 hold the slice from the SAPIC id, and bits 31:28 hold the ITC
  multiplier code: 2 on the 9010, 9030, 9040 and 9050, 1 on the 9015, 7 on
  the 9110n, 9140n and 9150n, and 0 on the other types) and MSR 1182 (bit 4
  reads 1, so each CPU is one core).
* The reserved M word ``0x108000000`` completes the array command armed in MSR
  522, or halts. The reserved B word ``0x48000000`` accepts any PAL_B
  image when ``cr.iip`` is ``0xff000000`` and acts as ``rfi`` otherwise.
* ``br.ia`` with ``r5`` 1 accepts any image whose header family byte is
  ``0x20``, without checking its signature.
* A floating-point load inside one aligned 16-byte block takes no unaligned
  fault.
* Each CPU has two small RAM ranges for the L3 lines PAL_B installs, and a
  range tag write with MSR 616 bit 41 set puts 256 KiB of private RAM at the
  tag's address (PAL procedure 520).

Hardware contents of these registers and words are *unknown*.

The Altix 350 page (``docs/system/ia64/altix350.rst``) gives the evidence and
rating for each. Further debug/TLB/order/RSE/FP qualification remains
necessary.
