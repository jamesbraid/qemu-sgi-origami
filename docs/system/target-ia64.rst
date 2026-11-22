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

   ia64/altix350
   ia64/altix3000
   ia64/shub
