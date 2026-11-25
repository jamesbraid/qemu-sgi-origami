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
   ia64/shub
   ia64/shub2
   ia64/nl3-router
   ia64/nl4-router
   ia64/tio
   ia64/tioca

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
