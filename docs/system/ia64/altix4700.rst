.. SPDX-License-Identifier: BSD-3-Clause

.. _altix4700:

Altix 4700
==========

The Altix 4700 is the SHub 2 generation of the Altix line: compute blades in a
10U individual rack unit (IRU) that joins them through routers on its
backplane. The ``altix4700`` machine builds one compute blade. The stock SHub 2
PROM (SAL 1.54) runs on it from reset to the EFI shell (in a model run). It
cannot boot an operating system: it has no disk, and no claim is made that one
runs on it. The shipped catalogue does not list the topology: the model input
still marks the target ``planned``.

.. _altix4700-machine:

The machine
-----------

``-machine altix4700,topology=altix4700-iru,nodes=1`` builds one SHub 2 node
(:ref:`sgi-shub2`) with one compute blade of two processors, the IRU's L1, and four
NUMAlink 4 routers. The machine refuses everything else:

- ``nodes`` other than 1 and any topology other than ``altix4700-iru``, because
  the neighbour behaviour of the SHub 2 is *unknown* (nothing reads what a SHub
  2 does with a peer), and no other layout is modelled;
- any ``-m`` other than 2 GiB, an *approximation* (SHub 2 memory discovery is
  not read), and any ``-smp`` other than 2;
- ``-numa``, with the generic message of a machine that has no NUMA support;
- direct kernel loading;
- starting without ``-bios``, except under qtest. ``-bios`` is the only
  firmware input, so a 4700 has no ``node0-flash``: the PROM can write its
  flash (:ref:`sgi-shub2`), but nothing keeps it when QEMU exits, EFI
  variables included. The image is at most 12 MiB and is mapped at
  ``0xff400000``; a shorter one reads as erased past its end.

The processor is ``madison-1600-3m``, an *approximation*: which processors
shipped in 4700 blades is *unknown*. It was checked against the PROM's first
stage. The stage keys its table on CPUID register 3, and the model's
``0x1f010504`` is one of the family ``0x1f`` rows it lists (*software
expectation*, chips ``software/firmware/snprom/images.md``). The stage takes a
different path when CPUID register 2 holds its simulator marker, and the model
reads 0 there, found by reading ``target/ia64/arch/system.c``.

``emu-id=`` and ``mac=`` are accepted and checked, then unused: the machine has
no NIC.

The L1
------

One ``sgi-l1-sn2`` serves the IRU, with a link for the node, brick type ``c``
(the IRU's type letter, *established* by the L1 and L2 Controller Software
User's Guide, 007-3938-005), board type ``0x200`` (an IP63 blade, one of the four
the PROM accepts: *software expectation*), rack 1, bay 1 and partition 0. The node's SHub 2
word link is wired to that link before the hub is realized, and the SHub 1's
16550 is not built. The rack and bay are an *approximation*: they are the
guide's own example IRU name (rack 001, type ``c``, slot 01), not values
derived for this blade, and a test fixes them. The IRU controller's own slot
numbering, or an IRU controller image, would settle them. The node's own rack
and bay properties are set to the same values and a SHub 2 node does not use
them. The L1's answers are the brick
L1's, an *approximation* for an IRU: no IRU controller image is held. The
4700 has no hardware L2 and the model has none.

The routers
-----------

The four routers are built and not cabled, and both network interfaces of the
SHub 2 stay uncabled. The router port each blade slot uses is *unknown*, so
no cable can be drawn from the guides. The routers have no L1 mailbox
connection: the PROM does not reach one before its first console request
(*software expectation*).

Reset
-----

A machine reset resets the L1, then the SHub 2, then the four routers, then the
rest of the system, and holds each processor once (in a model run;
``tests/qtest/sgi-altix4700-test.c`` reads the order from the
``resettable_phase_enter_exec`` and ``resettable_phase_hold_exec`` trace
events). The L1 is on no bus, so the machine registers it for reset itself,
ahead of the system bus, and the bus's devices follow, the latest realized
first. A processor is on no bus either, so the node registers each one the same
way after realizing it; it is also reset once at realize (in a model run:
``cpu_reset`` fired twice, both before the first machine reset). The L1 has
only an enter method and the SHub 2 only a hold method, so the L1's reset
action runs before the SHub 2's whichever order the two are registered in
(*inferred*, from the order the three reset phases run in). The order on a real
IRU is *unknown*. A reset clears a processor's state whole and puts ip at
``0xffffffb0``, Madison's reset entry (*inferred*; the vector was already the
model's choice). No guest has reset this machine yet.

The PROM's run to the EFI shell
-------------------------------

With the 1.54 image of snprom 10.54 and no other option than ``-bios``, the PROM
reached ``Shell>`` within 45 s (in a model run). Both processors print the SAL
banner, the memory probe, controller set-up and memory test finish, and the PROM
prints ``Found 1 objects (1 chipsets, 0 routers, 0 iochipsets)`` and ``2 CPUs on
1 nodes found.`` The EFI boot manager shows 1 C-brick, 1 node, 2 CPUs and 2 GB, no
I/O brick and no router, and the shell lists no device.

On the way it needed, beyond the first console request:

- the FPGA's two registers and the writable flash, without which the first
  read of ``0xf0040008`` ended the run with a bus error;
- both processors in the L1's presence mask and the CPUs-ready bit;
- the L1's firmware version, performance weight and limit, without which the PROM
  halts with "Export compliance verification failure"
  (:ref:`sgi-sn2-l1`; the figures are an *approximation*);
- a block transfer engine, and storage behind the memory controller's and other
  registers (:ref:`sgi-shub2`).

It still prints ``failed: Hub got HW err accessing rtr`` for both network ports,
which are not cabled, and that it cannot retrieve the EEPROM information and
the system's serial number, which the L1 does not have.

The functional test ``test_altix4700_prom.py`` (thorough, skipped without
``ALTIX4700_PROM``) runs the image from reset and asserts that the L1 is sent
"Prom starting...", that the PROM counts two CPUs on one node and that it
prints ``Shell>``. A skipped functional test is not a pass.

What blocks Linux
-----------------

Linux needs a disk, and the 4700's disk is on the base I/O (IA) blade, which
the configuration lacks. That blade's chips and the SHub 2 registers its TIO
presents are *unknown*, so no disk path exists. This is the last blocker for
Linux on this product, not a limit on scope, and nothing in the model stands
in for it.

.. _altix4700-catalogue:

Altix 4700 catalogue entry
--------------------------

The product is ``altix4700``, the machine type, as ``origin3000`` serves the
Origin 3200, 3400 and 3800 topologies. Its one topology, ``altix4700-iru``, is
the machine default, with one population of two processors on one node:
``altix4700,topology=altix4700-iru,nodes=1,population=2``. The assembly is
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
  is the smallest the PROM runs on. Its row is therefore rated *inferred*.
- The PROM is ``shub2snprom.bin`` from snprom 10.54 build 70399 (SAL 1.54), the
  firmware registry entry ``firmware/snprom-10.54/shub2snprom.bin``. It is
  12 MiB mapped at ``0xff400000``. That it is the image for the 4700 is SGI's
  package statement, *established* as a statement and not as a boot. No
  firmware bytes are distributed with QEMU.
- The topology has no flash store and no firmware initial image: ``-bios`` is the
  only firmware input. The flash is modelled but not kept in a file.
- Memory is 2 GiB for each node and the processor is the Madison at 1.6 GHz,
  both an *approximation*: SHub 2 memory discovery is not read. The L1 serves
  a DDR2-style DIMM record so the PROM's bank arithmetic gives 2 GiB (an
  *approximation*; the L1 page has the bytes and the evidence).
- No guest can be installed, since no disk path exists without a base I/O
  blade.

The Altix 450 has no entry. Its node chip is not named by any document and
whether its blades are the 4700's is *unknown*. Layouts of more than one blade
or with a base I/O blade, and of more than one IRU, are not modelled for the
same reason: the blade-to-router ports and the base I/O blade's chips are
*unknown*.
