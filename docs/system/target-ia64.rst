.. SPDX-License-Identifier: BSD-3-Clause

.. _ia64-system-emulator:

IA-64 System emulator
=====================

Use the ``qemu-system-ia64`` executable to simulate Itanium 2 machines.
The target runs native IA-64 code only; IA-32 execution is not implemented.

.. _ia64-cpu-memory-view:

CPU memory view
---------------

Each CPU reaches memory through one address space of its own. A machine that
sets the CPU's ``memory`` link gives that CPU its own view of the machine, and
a machine that does not gets the system address space (the model's design, an
*approximation*: no source describes how a processor's physical accesses are
routed). Every physical access the CPU makes itself uses that space: loads,
stores and fetches, the VHPT walker's reads, the ``br.ia`` image check's reads
of the component and the PAL key, and the translation-block invalidation of
``fc`` and ``fc.i``.

The private L3 ways of the Madison model (see :ref:`altix350` for what
installs them) sit in this space, so an enabled way hides the system memory
under it from the walker, the image check and the invalidation, as it does
from the CPU's own loads and fetches. That these accesses read through the L3
is *inferred* from their being processor accesses, and what hardware does is
*unknown*. The way itself stays an *approximation*. DMA, other CPUs and the
host still see only system memory.

.. toctree::
   :maxdepth: 1

   ia64/altix330
   ia64/altix350
   ia64/altix3000
   ia64/altix4700
   ia64/altix450
   ia64/shub
   ia64/shub2
   ia64/nl3-router
   ia64/nl4-router
   ia64/prism
   ia64/prism-graphics
   ia64/tio
   ia64/tioca
   ia64/tiocp

.. _ia64-refused-access:

Refused physical accesses
-------------------------

A load, store or fetch of a physical address that nothing decodes, or that a
device refuses, checkstops the CPU that made it (an *approximation*). No machine
check is delivered, so PAL, SAL and the operating system never see the error
and cannot record it or recover from it. The CPU logs the cause under
``-d unimp`` and halts, and QEMU reports a guest panic, so
``-action panic=pause|shutdown|exit-failure|none`` decides what the VM does (the
default shuts it down). Nothing else stops the VM on guest behaviour: a guest
that loops on a fault or an MSR is the guest's business. The ia64 CPU qtests
``bad-access-stops-at-the-load`` and ``bus-error-is-a-guest-panic`` show this
for a load; no test covers a store or a fetch.

.. _ia64-device-tlb-purge:

Translation purge from a device
-------------------------------

A platform device can purge one processor's translation cache with
``ia64_cpu_purge_tc(cs, va, ps, rid, alat)`` (``include/hw/ia64/sapic.h``).
``va`` carries the region bits 63:61 as ptc.g's ``r3`` does, ``ps`` is the log2
page size (the ptc.g size field) and ``alat`` selects the ptc.ga form. The
SHub uses it for the purge registers that Linux's global purge stores to
(:ref:`sgi-shub`).

- The call applies a ptc.g to that processor alone: data and instruction
  translation-cache entries overlapping the page at ``va`` in region id
  ``rid`` are removed and translation registers stay. That ptc.g removes
  every overlapping translation-cache entry and that its effect needs a
  serialization to be seen is *established* (Intel Itanium SDM revision 2.3,
  volume 3, p. 3:231).
- With ``alat`` set the target's ALAT is emptied, as the ptc.ga broadcast bit
  makes remote processors do (*established*, same page). The model empties it
  whole (*approximation*). Without it the ALAT is untouched.
- Linux's SHub purge sets the type bit (bit 0) of the PTC_0 store on
  every purge (``sn2_global_tlb_purge``, ``data0``, line 101 of
  ``arch/ia64/sn/kernel/sn2/sn2_smp.c``, linux-mips tree, branch ``linux-2.4``,
  commit 8ef7d46c94d5) (*software expectation*).
- That the type bit is the ptc.ga bit is *inferred*; what the hardware does on
  a purge store is *unknown*.
- The SDM lets an implementation purge more than asked; the model purges
  exactly the overlap (*approximation*).
- The call only queues work and is safe from any thread, including the target
  processor's own. The work item serializes the target itself and clears its
  ``psr_ic_inflight`` and ``psr_i_deferred``, as the remote side of ptc.g does,
  so no srlz is needed; it runs when the target next processes queued work,
  not at a hardware-defined time (*approximation*).
- A ``ps`` below 12 purges 4 KiB, and ``ps`` is masked to 6 bits so 64 purges
  4 KiB. The SDM lets unimplemented sizes under- or over-purge, so this is an
  *approximation*.

.. _ia64-gdbstub:

Debugging with gdb
------------------

``-gdb`` and ``-S`` work as on other targets. The stub sends no target
description, so gdb needs ``set architecture ia64-elf64`` before it connects.
The target is little-endian. ``gdb-multiarch`` 16.3 attached with these
settings to an Altix 350 PROM boot and read registers (in a model run).

The ``g`` packet is 4720 bytes (9440 hex digits) for 462 registers, each in the
target's byte order (in a model run, ``tests/qtest/ia64-gdb-test.c``). The stub's
source says the layout follows GDB's ``regformats/reg-ia64.dat``; it has not
been compared with that file here (*software expectation*).

.. list-table::
   :header-rows: 1

   * - Registers
     - Count and size
     - Packet offset
   * - ``r0``-``r127``
     - 128 of 8 bytes
     - 0
   * - ``f0``-``f127``
     - 128 of 16 bytes
     - 1024
   * - ``p0``-``p63``
     - 64 of 8 bytes, 0 or 1
     - 3072
   * - ``b0``-``b7``
     - 8 of 8 bytes
     - 3584
   * - ``vfp``, ``vrap``
     - 2 of 8 bytes
     - 3648
   * - predicate word, IP, PSR, CFM
     - 4 of 8 bytes
     - 3664
   * - ``ar0``-``ar127``
     - 128 of 8 bytes
     - 3696

- The offsets and sizes in the table are the ones the stub sent in a model run. A floating-point register
  takes 16 bytes on the wire: the 64-bit significand first, then the 17-bit
  exponent and sign. Only 82 bits are architectural. ``f0`` reads as +0.0
  and ``f1`` as +1.0 (in a model run).
- ``vfp`` and ``vrap`` read as zero: the stub leaves them to gdb
  (in a model run).
- ``p0``-``p63`` are the predicate bits and the predicate word packs the same
  bits. The two agree with the monitor with the rotating base at zero
  (in a model run); with a non-zero base the mapping is the stub's own and was
  not tested (*unknown*).
- IP reads as the address the monitor shows (in a model run). CFM reads
  ``sof=96`` after reset, which Itanium 2 hardware developer's manual
  251109-001 table 5-6 gives as the reset value (*established*, for the
  processor; in a model run, for the stub).
- Writing a ``g`` packet back unchanged with ``G`` succeeds and changes
  nothing (in a model run).

At one stop in an Altix 350 PROM boot, gdb's ``info registers``, the raw ``g``
packet and the monitor's ``info registers`` agreed on IP, PSR, CFM, ``ar.pfs``,
``ar.bsp``, ``ar.bspstore``, ``r1``-``r4``, ``b0`` and the predicate word
(in a model run). gdb's own ``r32`` and up differed from the packet and the
monitor. The cause is unknown: gdb may read stacked registers from the
register-stack backing store while the stub sends the flat array. Comparing the
backing store at ``ar.bspstore`` with both would settle it (*unknown*).

A gdb disconnect resumes the guest (in a model run).

Breakpoints
~~~~~~~~~~~

``Z0`` and ``z0`` insert and remove breakpoints for every CPU. A breakpoint on
the address of a bundle the guest runs stops it before that bundle executes,
with a ``T05`` reply and IP equal to the bundle address (in a model run,
``ia64-gdb-test``, and ``gdb-multiarch`` 16.3 ``break *0x2020`` on a small
program). The stop is the generic debug exit and does not use the guest-visible
debug registers or the IA-64 debug fault (in a model run: the test sets no ``ibr``).

- gdb sends the slot in the low bits of the address: ``break *0x2022`` sends
  ``Z0,2022,0``. The guest stops before that slot executes, with IP the bundle
  address and PSR.ri the slot, and the slots below it have run once
  (in a model run, ``ia64-gdb-test``, slots 0 to 2). Single-step ignores
  breakpoints, so a step from a slot does not stop on it again (in a model run).
  Slot 2 of an MLX bundle is the second half of the slot 1 instruction, so a
  breakpoint there never fires (*inferred*).
- The slot is tested when the block runs, in blocks the generic lookup
  translated one bundle at a time because their page holds a breakpoint. So a
  slot breakpoint inserted or removed while the guest runs, with another
  breakpoint on the page, takes effect at the next resume (in a model run,
  ``ia64-gdb-test``). Breakpoint insertion and removal do not invalidate
  translated blocks, and deciding the stop when a block was translated missed
  the first and repeated the second.
- A slot 0 breakpoint also fires when a resume starts at a later slot of that
  bundle, because the generic check sees only the bundle address: after a stop
  at slot 1, removing that breakpoint and inserting one at slot 0 stops the
  resume again at slot 1 (in a model run, ``ia64-gdb-test``).
- A breakpoint inserted while the guest is running may be missed by
  translation blocks already chained together (*unknown*, not tested).
