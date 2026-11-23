.. SPDX-License-Identifier: BSD-3-Clause

.. _altix4700:

Altix 4700
==========

The Altix 4700 is the SHub 2 generation of the Altix line: compute blades in a
10U individual rack unit (IRU) that joins them through routers on its
backplane. This page records the catalogue entry the model input compiles to
for the smallest test configuration. The shipped catalogue does not list it:
the model input marks the target ``planned``, and the catalogue lists only what
the tree builds. The change that adds the ``altix4700`` machine moves the entry
into the catalogue.

.. _altix4700-catalogue:

Altix 4700 catalogue entry
--------------------------

The product is ``altix4700``, the machine type, as ``origin3000`` serves the
Origin 3200, 3400 and 3800 topologies. Its one topology, ``altix4700-iru``, is
the machine default, and its one offering is ``altix4700-iru.2`` with the
machine option ``altix4700,topology=altix4700-iru,nodes=1``. The assembly is
``ip65``.

The topology is one IRU holding one two-processor compute blade and no base I/O
blade. The blade has one SHub 2 node, two processors and 2 GiB, and two network
interfaces, NI0 and NI1. The IRU has one L1 and four NUMAlink 4 routers.

- That the node chip of the 4700's compute blades is a SHub 2 is *established*:
  the L1 and L2 Controller Software User's Guide (007-3938-005 printed pages 50
  and 51) lists the C1 and C2 blade types as "SHub 2.x based". It says nothing
  about register behaviour.
- The IRU holds ten blade slots and four routers, each with two ports brought
  out to external NUMAlink 4 connectors (007-4823-001 printed pages 44, 48 and
  53, *established*). A compute blade has two network interfaces, one for each
  router board; that is *inferred*, because the guide's text says "the router
  board" and its figure draws both.
- That the board name the SHub 2 PROM prints, ``IP65``, names the 4700's
  compute blade is *inferred*, which is why the catalogue's assembly is
  ``ip65``.
- Each router is the NUMAlink 4 router part ``0x239``. That the IRU's routers
  are NUMAlink 4 routers is *established* by the guide. The part number is a
  *software expectation* read from the SHub 2 PROM's chip match. The
  revision the catalogue gives is the model's own choice, an *approximation*.
  The routers' slot numbers count them from 0 in the model's order and name no
  physical position.
- The routers are fitted and not cabled. Which router port each blade slot
  uses, which ports join routers and which two are external are *unknown*:
  the guides' figures do not say.
- One L1 serves the IRU, named by rack, type letter and slot (007-3938-005,
  *established*). The catalogue gives it the brick L1's answers, an
  *approximation*, because no IRU controller image is held. The 4700 has no
  hardware L2.
- The configuration is not a printed system. No guide prints one compute blade
  with no base I/O blade, and the 4700 guide asks for at least one base I/O
  blade for every 512 cores (007-4823-001 printed page 53, *established*). It
  is the smallest the SHub 2 PROM's first console request needs, which the
  PROM reaches without touching a network register or any I/O (*software
  expectation*). Its row is therefore rated *inferred*.
- The PROM is ``shub2snprom.bin`` from snprom 10.54 build 70399 (SAL 1.54), the
  firmware registry entry ``firmware/snprom-10.54/shub2snprom.bin``. It is
  12 MiB mapped at ``0xff400000``. That it is the image for the 4700 is SGI's
  package statement, *established* as a statement and not as a boot. No
  firmware bytes are distributed with QEMU.
- The offering has no flash store and no firmware initial image: the SHub 2
  flash layout has not been read, so ``-bios`` is the only firmware input and a
  store is added when it has.
- Memory is 2 GiB for each node and the processor is the Madison at 1.6 GHz,
  both an *approximation*: SHub 2 memory discovery is not read.
- The offering lists no guest and no install medium, since no disk path exists
  without a base I/O blade.

The Altix 450 has no entry. Its node chip is not named by any document and
whether its blades are the 4700's is *unknown*. Layouts of more than one blade
or with a base I/O blade, and of more than one IRU, are not modelled for the
same reason: the blade-to-router ports and the base I/O blade's chips are
*unknown*.
