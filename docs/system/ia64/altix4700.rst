.. SPDX-License-Identifier: BSD-3-Clause

.. _altix4700:

Altix 4700
==========

The Altix 4700 is the SHub 2 generation of the Altix line: compute blades in a
10U individual rack unit (IRU) that joins them through routers on its
backplane. The ``altix4700`` machine builds one compute blade and one base I/O
blade with a SAS controller and an optional network card. The stock SHub 2
PROM (SAL 1.54) runs on it from reset to the EFI shell, and Linux boots from a
disk on the SAS controller (both in a model run).

.. _altix4700-machine:

The machine
-----------

``-machine altix4700,topology=altix4700-iru,nodes=1`` builds one SHub 2 node
(:ref:`sgi-shub2`) with one compute blade of two processors, one base I/O blade,
an L1 for each chip, and four NUMAlink 4 routers. The machine refuses everything
else:

- ``nodes`` other than 1 and any topology other than ``altix4700-iru``, because
  no other layout has been run; the :ref:`altix450` takes up to four;
- any ``-m`` other than 2 GiB, an *approximation* (SHub 2 memory discovery is
  not read), and any ``-smp`` other than 2;
- ``-numa``, with the generic message of a machine that has no NUMA support;
- direct kernel loading;
- starting without ``-bios``, except under qtest. ``-bios`` is the only
  firmware input, so a 4700 has no ``node0-flash``: the PROM can write its
  flash (:ref:`sgi-shub2`), but nothing keeps it when QEMU exits, EFI
  variables included. The image is at most 12 MiB and is mapped at
  ``0xff400000``; a shorter one reads as erased past its end.

The processor is ``madison-1600-3m``, an *approximation*: the one real 4700
whose ``/proc/cpuinfo`` is held (hwloc's ``256ia64-64n2s2c`` test data) has
family 32, model 1 parts at 1669 MHz. It was checked against the PROM's first
stage. The stage keys its table on CPUID register 3, and the model's
``0x1f010504`` is one of the family ``0x1f`` rows it lists (*software
expectation*, chips ``software/firmware/snprom/images.md``). The stage takes a
different path when CPUID register 2 holds its simulator marker, and the model
reads 0 there, found by reading ``target/ia64/arch/system.c``.

``emu-id=`` and ``mac=`` set the address of the first Ethernet port, as on the
Altix 350.

The L1
------

The node's ``sgi-l1-sn2`` has one link, brick type ``c`` (the letter of the IRU's
name, *established* by the L1 and L2 Controller Software User's Guide,
007-3938-005; what the IRU's L1 answers is below), board type ``0x200`` (an IP63 blade, one of the four the PROM
accepts: *software expectation*), rack 1, bay 1, slot 1 and partition 0. The
TIO and each router have one of their own. The node's SHub 2 word link is wired
to that link before the hub is realized, and the SHub 1's 16550 is not built.
The rack and bay are an *approximation*: they are the guide's own example IRU
name (rack 001, type ``c``, slot 01), not values derived for this blade, and a
test fixes them. The IRU controller's own slot numbering, or an IRU controller
image, would settle them. The node's own rack and bay properties are set to the
same values and a SHub 2 node does not use them. The L1's answers are the brick
L1's, an *approximation* for an IRU: no IRU controller image is held. The 4700
has no hardware L2 and the model has none.

The type letter ``c`` that the model's L1s answer, the routers' included, is
the contributor's choice, an *approximation*. The PROM-side evidence differs
(*software expectation*: SAL 1.54 in ``shub2snprom.bin``, chips
``software/firmware/snprom/numalink-neighbours.md`` at ``37ce2d2b``). The IRU's
L1 answers for its router blades: request ``0x0003`` gives ``.`` on a 4700 and
request ``0x0013`` the router's slot and ``D``. Which chassis is which machine
is inferred there, so those two letters are *inferred* for the machines. The PROM
keeps ``.`` and ``c`` unchanged and discards the ``0x0013`` letter on the router
path, so a wrong ``c`` goes unnoticed and only leaves the wrong type byte in the
module word, ``0x63`` where an IRU gives ``0x2e``. The ``c`` of an IRU is its
printed name (chips ``platforms/sn2/altix-4700-iru.md``), not its reply. The
model keeps ``c`` until the answers are corrected.

The backplane
-------------

The base I/O blade fills slot 0 and the compute blade slot 1. Each blade has a
NUMAlink cable to each of the two router boards, and each board's two routers
are joined. The PROM crawls this and finds one chipset, four routers and one
I/O chipset (in a model run).

The base I/O blade
------------------

A TIO (:ref:`sgi-tio`) carries a TIOCP PCI-X bridge (:ref:`sgi-tiocp`) on
corelets 0 and 1. The wiring of corelet 0 is a *software expectation*, from the
interconnect lists of SGI's diagnostic scan test for the blade it calls BASEIO, -2043-: a SAS controller
selected by AD17, a BCM5704 Ethernet controller by AD18 and a PCI-X bridge by
AD19, which are devices 1 to 3. An ``lspci -vv`` listing of a real 4700, its
owner's unpublished read (chips ``platforms/sn2/altix-4700.md`` at
``87bcf9ec7``), has the same three (*inferred*): a SAS1068 of revision 1, a BCM5704 whose subsystem id
is SGI's IA-blade, with INTA for the first port and INTB for the second, and an
IBM PCI-X bridge with a NEC USB controller and a SiI0680 IDE controller behind
it. The lists give blade -2043- a SAS controller of four ports, which would be a
SAS1064, and blade -2157- one of eight.

The SAS controller is ``sgi-mptsas1068``, the Altix 330's ``mptsas1064``
(:ref:`sgi-mptsas1064`) with the identity of that listing. Its bus is
``scsi.0``::

  -drive if=none,id=d0,file=disk.qcow2,format=qcow2 \
  -device scsi-hd,drive=d0,bus=scsi.0,scsi-id=1,wwn=0x5000c50012345678

The disk needs a non-zero ``wwn``, its SAS address. The PROM boots a disk
without one, but Linux's ``mptsas`` skips it, so the root disk never appears
(in a model run; the Altix 330 page has the same finding).

The BCM5704 is fitted when a ``-nic`` names it, and takes the first port::

  -nic user,model=bcm570x

QEMU then warns that ``bcm570x.1``, the second port, has no peer. No option
connects the second port. The PCI revision (0) and chip revision (A3) are the
model's, not the listing's revision ``0x10``.

The PCI-X bridge, and with it USB and IDE, is not fitted.
The 4700's PCI Express blades put a TIOCE behind the TIO in place of the
TIOCPs; it has no model.

Reset
-----

A machine reset resets the L1s, then the SHub 2, then the four routers, then the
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
model's choice). A Debian 7 guest's ``reboot`` came back to the login prompt
in every restart with the :ref:`node memory clear <altix350-sn2-node>` (in model
runs: 5 of 5 on a 4700, 2 of 2 in another set, and 2 of 2 in a review of this
change). With the clear disabled the one restart run hung in the PROM with
processor 0 at ``0xff4207b0``.

The PROM's run to the EFI shell
-------------------------------

With the 1.54 image of snprom 10.54 and no other option than ``-bios``, the PROM
reached ``Shell>`` in 43 to 45 s (in a model run). Both processors print the SAL
banner, the memory probe, controller set-up and memory test finish, and the PROM
prints ``Found 6 objects (1 chipsets, 4 routers, 1 iochipsets)`` and ``2 CPUs on
2 nodes found.`` With a disk fitted the shell maps it and its EFI partition as
``fs0:``.

On the way it needed, beyond the first console request:

- the FPGA's two registers and the writable flash, without which the first read
  of ``0xf0040008`` ended the run with a bus error;
- both processors in the L1's presence mask and the CPUs-ready bit;
- the L1's firmware version, performance weight and limit, without which the
  PROM halts with "Export compliance verification failure" (:ref:`sgi-sn2-l1`;
  the figures are an *approximation*);
- a block transfer engine, and storage behind the memory controller's and other
  registers (:ref:`sgi-shub2`).

It still prints that it cannot retrieve the EEPROM information and
the system's serial number, which the L1 does not have.

The functional test ``test_altix4700_prom.py`` (thorough, skipped without
``ALTIX4700_PROM``) runs the image from reset and asserts that the L1 is sent
"Prom starting...", that the PROM counts two CPUs on two nodes, that it lists
the I/O blade's two PCI-X buses and that it prints ``Shell>``. A skipped
functional test is not a pass.

Linux
-----

T2/Linux with kernel 7.3.6 (``7.3.6-t2-epic1``) booted from a SAS disk to a
login on ``ttySG0`` in 168 s, both processors online, after ``fs0:`` and
``EFI\BOOT\BOOTIA64.EFI`` (in one model run). ``mptsas`` attached the disk as
``sda`` and its interrupts, the console's and the interprocessor ones were
taken. The run made 8836 global TLB purges through the SHub 2 with no deadlock
counted.

The kernel prints ``can't derive routing for PCI INT A`` and ``PCI INT A: no
GSI`` for the controller, whose interrupt works all the same.

With ``-nic user,model=bcm570x``, ``tg3`` attached both ports and the first took
an address by DHCP. A 48 MB file went each way over HTTP with its checksum
unchanged (in one model run). The controllers got interrupts 60, 61 and 62, the
numbers in the real machine's ``lspci`` listing. The interface counters stay 0,
because the card model keeps no statistics.

On a loaded host systemd can give up on ``dev-ttySG0.device``
after 30 s and then starts no login on the console (seen in one run, with ``-d
unimp`` on); ``systemd.default_device_timeout_sec=300`` on the kernel command
line should avoid it (not tried).

.. _altix4700-catalogue:

Altix 4700 catalogue entry
--------------------------

The product is ``altix4700``, the machine type, as ``origin3000`` serves the
Origin 3200, 3400 and 3800 topologies. Its one topology, ``altix4700-iru``, is
the machine default, with one population of two processors on one node:
``altix4700,topology=altix4700-iru,nodes=1,population=2``. The assembly is
``ip65``.

The build record leaves out the base I/O blade the machine builds, and it
describes the routers as uncabled. The topology it gives is one IRU holding
one two-processor compute blade. The blade has one SHub 2
node, two processors and 2 GiB, and two network interfaces, NI0 and NI1. The
IRU has one L1 and four NUMAlink 4 routers.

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
  *software expectation* read from the SHub 2 PROM's chip match. The revision
  the catalogue gives is the model's own choice, an *approximation*. The
  routers' slot numbers count them from 0 in the model's order and name no
  physical position.
- The entry gives the routers no cables, because the guides' figures do not say
  which router port each blade slot uses. SGI's scan test does, and the machine
  is cabled from its link lists (see `The backplane`_).
- One L1 serves the IRU, named by rack, type letter and slot (007-3938-005,
  *established*). The catalogue gives it the brick L1's answers, an
  *approximation*, because no IRU controller image is held. The 4700 has no
  hardware L2.
- The configuration is not a printed system. No guide prints one compute blade
  with no base I/O blade, and the 4700 guide asks for at least one base I/O
  blade for every 512 cores (007-4823-001 printed page 53, *established*). It
  is the smallest the PROM runs on. Its row is therefore rated *inferred*.
- The PROM is ``shub2snprom.bin`` from snprom 10.54 build 70399 (SAL 1.54), the
  firmware registry entry ``firmware/snprom-10.54/shub2snprom.bin``. It is 12
  MiB mapped at ``0xff400000``. That it is the image for the 4700 is SGI's
  package statement, *established* as a statement and not as a boot. No
  firmware bytes are distributed with QEMU.
- The topology has no flash store and no firmware initial image: ``-bios`` is
  the only firmware input. The flash is modelled but not kept in a file.
- Memory is 2 GiB for each node and the processor is the Madison at 1.6 GHz,
  both an *approximation*: SHub 2 memory discovery is not read. The L1 serves a
  DDR2-style DIMM record so the PROM's bank arithmetic gives 2 GiB (an
  *approximation*; the L1 page has the bytes and the evidence).
- The parts a launcher adds are listed beside the record. The disk bus is the
  base I/O blade's SAS controller, ``scsi.0``, with targets 0 to 7, one for
  each of the model's eight ports. QEMU also accepts ``scsi-id=8``, but no port
  leads to a disk there. Every disk needs a ``wwn``, because Linux skips a SAS
  disk without an address. Boot target 1 is the family's convention for a disk
  the PROM boots, an *approximation*.
- The network card is listed as the BCM570x card of the other Altixes. It is a
  dual-port BCM5704, and only its first port can be connected.

Neither the machine nor the entry has a 4700 layout of more than one compute
blade or of more than one IRU. The :ref:`altix450` has an entry of its own.
