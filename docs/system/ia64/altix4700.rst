.. SPDX-License-Identifier: BSD-3-Clause

.. _altix4700:

Altix 4700
==========

The Altix 4700 is the SHub 2 generation of the Altix line: compute blades in a
10U individual rack unit (IRU) that joins them through routers on its
backplane. The ``altix4700`` machine builds one compute blade and one base I/O
blade with a SAS controller and an optional network card. The stock SHub 2
PROM (SAL 1.54) runs on it from reset to the EFI shell, and Linux boots from a
disk on the SAS controller (both in a model run). The catalogue lists the
machine (:ref:`altix4700-catalogue`).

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
- starting without ``-bios``, except under qtest. ``-bios`` is the PROM, at
  most 12 MiB, mapped at ``0xff400000``; a shorter one reads as erased past its
  end. It is not in ``node0-flash`` (:ref:`altix4700-flash`).

The processors and the model's other small choices are in the table below.
Each row has the rating this page or the :ref:`Altix 350 page <altix350>` gives
it. A row marked "not rated" has none on either page. The catalogue offers the
same three processors (:ref:`altix4700-catalogue`).

.. _altix4700-montecito:

.. list-table::
   :header-rows: 1
   :widths: 26 14 60

   * - Choice
     - Rating
     - Basis
   * - The default processor is ``madison-1600-3m`` at 1.6 GHz
     - *approximation*
     - The one real 4700 whose ``/proc/cpuinfo`` is held (hwloc's
       ``256ia64-64n2s2c`` test data) has family 32, model 1 parts at 1669 MHz.
       It was checked against the PROM's first stage. The stage keys its table
       on CPUID register 3, and the model's ``0x1f010504`` is one of the family
       ``0x1f`` rows it lists (*software expectation*, chips
       ``software/firmware/snprom/images.md``). The stage takes a different
       path when CPUID register 2 holds its simulator marker, and the model
       reads 0 there, found by reading ``target/ia64/arch/system.c``.
   * - ``montecito-9050`` and ``montvale-9140n`` are offered on the 4700 only,
       as ``-cpu`` or ``processor=``
     - not rated
     - The catalogue lists both. What the model supplies for them is rated row
       by row on the :ref:`Altix 350 page <altix350>`. The Debian 7 logins
       with each are under `Linux`_.
   * - Both run at 1.6 GHz
     - *established*
     - Intel's Dual-Core Itanium 9000 and 9100 datasheet (314054-002), the
       product list on its cover (chips ``devices/montecito/README.md``).
   * - The CPU class reaches 1.6 GHz with a processor ratio of 16 on a
       100 MHz base
     - *approximation*
     - It reproduces the clock. The datasheet sets the ratio from pins at
       reset and has no table for these parts, so the real bus clock and
       ratio are *unknown*.
   * - The guest of ``montecito-9050`` or ``montvale-9140n`` reads a 200 MHz
       base frequency, a 1600 MHz processor and an ITC ratio of 8/4 (400 MHz),
       not the class's 100 MHz base with ratios of 16/1, 16/3 and 4/1
     - not rated
     - Linux 3.14 printed ``CPU 0: base freq=200.000MHz, ITC ratio=8/4, ITC
       freq=400.000MHz`` and ``cpu MHz : 1600.000`` for each type (in model
       runs; ``ia64-freq-ratios-2027-01-01``). PAL_B forms PAL_FREQ_RATIOS from
       the MSR values the model supplies, not from the class fields (the
       :ref:`Guest time <altix350>` section of the Altix 350 page). Its bus
       ratio is the constant 1/1 in both PAL_Bs and the bus clock is the
       SHub 2 power-on field at ``0x2001_0008`` bits 63:60 (*established* as
       code; chips ``devices/montecito/README.md``, section "Frequency ratios",
       ``e3ed10626a57``). The kernel does not print the bus ratio, so no run
       read it back.
   * - The ITC of the ``montecito-9050`` and ``montvale-9140n`` runs at 400 MHz
       (a divisor of 4 on a 200 MHz bus), not at 1.6 GHz
     - *inferred*
     - The divisor is inferred from cpuinfo captures of 9140N machines and is
       weaker for the 9050 (no capture of one was read). The ITC is the bus
       clock times a multiplier over the divisor, never the core clock. The
       model's PAL-facing values are in the :ref:`Guest time <altix350>`
       section of the Altix 350 page.
   * - Each processor is one core, so the two of the blade are two cores, not
       two sockets of two
     - *approximation*
     - The MSR 1182 row of :ref:`altix350`.
   * - ``montecito-9050`` has 24 MiB of L3 and ``montvale-9140n`` 18 MiB, for
       each chip
     - *established*
     - The product list on the cover of the same datasheet. The model's entry
       for the 9140N in ``target/ia64/cpu.c`` names 9 MiB of L3 and 18 MiB
       for the package. It names no L3 size for the 9050.
   * - That is 12 MiB for each core of the ``montecito-9050`` and 9 MiB for
       each core of the ``montvale-9140n``
     - *inferred*
     - The datasheet says each core has its own L3, so the chip's total is
       split between its two cores.
   * - Memory is 2 GiB for each node
     - *approximation*
     - SHub 2 memory discovery is not read.
   * - One compute blade of two processors (``-smp 2``), one base I/O blade and
       one IRU
     - *inferred*
     - Not a printed system; the catalogue entry's row carries the rating
       (:ref:`altix4700-catalogue`).
   * - Rack 1, bay 1 and type letter ``c`` in the L1's answers
     - *approximation*
     - The guide's own example IRU name, not values derived for this blade
       (`The L1`_).
   * - Eight SAS phys, targets 0 to 7
     - *approximation*
     - The guide names no phy count (`The base I/O blade`_).
   * - The first Ethernet port's address from ``emu-id=`` or ``mac=``
     - *approximation*
     - The address of a real 4700's blade is *unknown*; an SGI prefix of
       ``08:00:69`` is *inferred*.
   * - The BCM5704's PCI revision is ``0x00``, which is stepping A0
     - *approximation*
     - Table 2 of Broadcom's 57XX Host Programmer Interface Specification
       (PG105, 01/29/08) is *established*: PCI revisions ``0x00`` to
       ``0x03`` are steppings A0 to A3 and ``0x10`` is B0. So the model's
       ``0x00`` is A0, and the listing's ``0x10`` is B0. Which stepping a
       real 4700 blade carries is *unknown*; the only hint is the
       listing (`The base I/O blade`_).
   * - The BCM5704's chip id is ``0x2003``, which is stepping A3
     - *approximation*
     - The same table gives chip ids ``0x2000`` to ``0x2003`` for A0 to A3
       and ``0x2100`` for B0 (*established*). The model's PCI revision says A0
       and its chip id says A3, so the two do not agree. The ``tg3`` driver
       takes the part from the chip id.
   * - The PROM's flash holds ``NoACPIIO`` set to 1
     - *approximation*
     - What a real 4700's flash holds is *unknown* (`The flash`_).
   * - Reset puts ip at ``0xffffffb0``, for the Madison and the Montecito-class
       types alike
     - *inferred*
     - The vector was already the model's choice for the Madison, and the
       Montecito-class types use it too (`Reset`_; the Altix 350 page's
       reset vector row).

``emu-id=`` and ``mac=`` set the address of the first Ethernet port, as on the
Altix 350. The PROM's EFI NIC driver reads the station address from the
card's registers ``0x414`` and ``0x410``. Only when ``0x414`` reads zero does it
read NVRAM offset ``0x7c``, or ``0xcc`` when a flag set from bit 2 of register
``0xb8`` is set, the second MAC of a BCM5704 (*software expectation*,
:re:`chips software/firmware/snprom/io-discovery.md#ethernet-station-address
@d7ec8722730f; software expectation; software`). The address of a real 4700's
blade is *unknown*; an SGI prefix of ``08:00:69`` is *inferred*, and the
model's address from ``emu-id=`` follows the project's rule, an
*approximation*.

.. _altix4700-flash:

The flash
---------

The first 4 MiB of the SHub 2's 16 MiB flash window are where the PROM keeps
its variables and, after the guest writes them, its EFI variables
(:ref:`sgi-shub2`). ``node0-flash=NODE`` binds a block node of exactly 4 MiB as
that flash, and a guest's write to it reaches the file. ``-drive if=pflash``
binds the same flash and is refused together with ``node0-flash``. Unbound, the
flash starts erased and is lost with the process.

``qemu-sgi-machine-init --machine altix4700`` writes the file: erased, apart
from the PROM's variable log with one variable, ``NoACPIIO`` set to ``1``. The
log has the magic ``IOLP`` at ``0x10``, the version word 1 at ``0x14`` and a
generation word at ``0x18``, then 64-byte records from ``0x100``. The builder
writes generation 1, which the PROM's own ``initlog`` writes, and the one
record at ``0x100`` (*software expectation*, :re:`chips
software/firmware/snprom/prom-log-shub2.md#header-28-bytes @c58b591a175c;
software expectation; software`). The Altix 350's builder shares the layout and
leaves the generation erased.

The 4700 PROM steps over an erased record at ``0x100`` when it looks for the
first record, so the first ``setenv`` after ``initlog`` appends at ``0x140`` and
leaves ``0x100`` erased; a record at ``0x100`` is read all the same
(*software expectation*, :re:`chips
software/firmware/snprom/prom-log-shub2.md#the-first-record-and-a-blank-log
@c58b591a175c; software expectation; software`). A flash a guest persisted held
the header, an erased ``0x100`` and ``NoACPIIO`` at ``0x140`` (in a model run,
one run), and with the builder's file bound the PROM printed ``SAL ACPI: ACPI
IO disabled via NoACPIIO POD env variable`` (in a model run, the stock 10.54
image). The builder keeps ``0x100``, the layout's first slot, because the PROM
reads a record there. :ref:`The Altix 350 page <altix350-variable-first-record>`
lists the same discrepancy as *unknown* for that machine's PROM.

On a blank log every variable reads as unset and ``getenv`` does not
initialise the log (*software expectation*, same page). The PROM reads
the byte register at ``0xf0040008`` once and picks the flash class from it: bit
3 clear selects the LBI flash, and it then carries on whatever the byte holds,
because the status method that tests bits 2:0 is not called on this path
(*software expectation*, :re:`chips
devices/shub/shub2.md#the-flash-open-and-the-lbi-byte-registers
@c58b591a175c; software expectation; software`). The model's byte is fixed at 0.
The byte a real 4700 returns and what its flash holds at power-on are
*unknown*.

Only the PROM reads ``NoACPIIO``; Linux never does. Unset or zero, the PROM
exposes the full ACPI DSDT it builds. A kernel from v4.3 on fails its ACPI
set-up with ``AE_NO_ACPI_TABLES`` then, because it moves the DSDT's table
index between its two passes, and 3.14 keeps the DSDT in slot 0 and does not
(*software expectation*, from the kernel source, :re:`chips
software/linux/sn2-early-boot.md#which-kernels-need-noacpiio @c58b591a175c;
software expectation; software`). Debian's 3.14.12 reached a login on the
Altix 350 model without the variable (in a model run). No 4700 run has been
made without it, so that a 3.14 kernel needs no variable on the 4700 is
*inferred*. Holding it is the model's choice, an *approximation*, and what a
real 4700's flash holds is *unknown*.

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

The base I/O blade fills slot 0 and the compute blade slot 1. A blade's NI0
goes to the router board in slot 10 and its NI1 to the one in slot 11. On each
board router A and router B are joined at port A (port 1); ports G and H of
every router go to the IRU's front NUMAlink connectors, which this machine
leaves uncabled. Slots 0 to 4 use router A of the slot-10 board, at ports F to
B (6 to 2), and router B of the slot-11 board, at ports B to F (2 to 6); slots
5 to 9 use the other router on each board. The base I/O blade in slot 0 is
therefore at port 6 of router A and port 2 of router B, and the compute blade
in slot 1 at port 5 of router A and port 3 of router B (*software expectation*;
the guide's figure draws the boards and the L1's connection tables give the
same twenty blade links, :re:`chips
software/firmware/snprom/multi-node.md#the-iru-backplane-wiring-established
@d7ec8722730f; software expectation; software`). The machine is cabled from
that table. The PROM crawls it and finds one chipset, four routers and one I/O
chipset (in a model run). Which front connectors are joined between IRUs is
*unknown*, and the machine builds one IRU.

The base I/O blade
------------------

A TIO (:ref:`sgi-tio`) carries a TIOCP PCI-X bridge (:ref:`sgi-tiocp`) on
corelets 0 and 1. The wiring of corelet 0 is *inferred*, from the
interconnect lists of SGI's diagnostic scan test for the base I/O blade (chips
``platforms/sn2/altix-4700.md``, "Reported from a real machine, and the scan
lists"): a SAS controller
selected by AD17, a BCM5704 Ethernet controller by AD18 and a PCI-X bridge by
AD19, which are devices 1 to 3. An ``lspci -vv`` listing of a real 4700 has the
same three (*inferred*): a SAS1068 of revision 1, a BCM5704 whose subsystem id
is SGI's IA-blade, with INTA for the first port and INTB for the second, and an
IBM PCI-X bridge with a NEC USB controller and a SiI0680 IDE controller behind
it. No primary source for the listing is held. It is its owner's unpublished
read, and the chips page that records it (``platforms/sn2/altix-4700.md`` at
``87bcf9ec7``) takes it from the messages of the QEMU commits that added this
model, so the two cite each other. The lists give the base I/O blade a SAS controller of four ports, which
would be a SAS1064, and another board one of eight.

The SAS controller is ``sgi-mptsas1068``, the Altix 330's ``mptsas1064``
(:ref:`sgi-mptsas1064`) with the identity of that listing. Its bus is
``scsi.0``::

  -drive if=none,id=d0,file=disk.qcow2,format=qcow2 \
  -device scsi-hd,drive=d0,bus=scsi.0,scsi-id=1,wwn=0x5000c50012345678

The controller model has eight phys and the catalogue lists targets 0 to 7
(a test starts disks at 0 and 7, so it does not show what the bus refuses).
The bus itself takes target ids 0 to 8, so a disk can be bound at target 8,
which the catalogue does not list and the model does not refuse; the id is also
the one the controller reports for itself (*approximation*; the real ids are
*unknown*). Refusing 8 would need a change in the shared ``mptsas`` device
(:ref:`sgi-mptsas1064`). Eight phys are an *approximation*: the
guide's sample for its IA2 system lists two disks at targets 0 and 1 on phys 0
and 1, *established* for that system (007-4823-003 printed page 19), and
nothing there gives the controller's phy count. The EFI driver has no fixed
boot target, so the PROM does not constrain which target holds the boot disk
(*software expectation*, :re:`chips
software/firmware/snprom/io-discovery.md#disk-target-numbers
@d7ec8722730f; software expectation; software`), and Linux numbers its SAS
targets in the order it adds them, not by the controller's target (*software
expectation*, same page).

The disk needs a non-zero ``wwn``, its SAS address. The PROM boots a disk
without one, but Linux's ``mptsas`` skips it, so the root disk never appears
(in a model run; the Altix 330 page has the same finding).

The BCM5704 is fitted when a ``-nic`` names it, and takes the first port::

  -nic user,model=bcm570x

A second ``-nic user,model=bcm570x`` connects the second port; with one
``-nic``, QEMU warns that ``bcm570x.1`` has no peer (:ref:`sgi-bcm570x-5704`).
The model reports PCI revision ``0x00`` and chip id ``0x2003``. Table 2 of
Broadcom's PG105 (*established*) reads them as stepping A0 and A3, and the
listing's revision ``0x10`` as B0. The stepping of a real blade is *unknown*,
so the model's two values are each an *approximation* (:ref:`the table above
<altix4700-montecito>`).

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
``0xffffffb0``, the reset entry of the Madison and of the Montecito-class types
alike (*inferred*; the vector was already the model's choice, and the Altix 350
page gives the evidence for both). A Debian 7 guest's ``reboot`` came back to
the login prompt in every restart with the :ref:`node memory clear
<altix350-sn2-node>` (in model runs: 5 of 5 on a 4700, 2 of 2 in another set,
and 2 of 2 in a review of this change). With the clear disabled the one restart run hung in the PROM with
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

- the two byte registers at ``0xf0040000`` and ``0xf0040008`` and the writable
  flash, without which the first read of ``0xf0040008`` ended the run with a
  bus error;
- both processors in the L1's presence mask and the CPUs-ready bit;
- the L1's firmware version, performance weight and limit, without which the
  PROM halts with "Export compliance verification failure" (:ref:`sgi-sn2-l1`;
  the figures are an *approximation*);
- a block transfer engine, and storage behind the memory controller's and other
  registers (:ref:`sgi-shub2`).

It still prints that it cannot retrieve the EEPROM information. The L1
answers the serial number request with a string the PROM accepts, ``N0004700``,
a model choice: which family a 4700 blade belongs to, and so its letter, is
*unknown* (:ref:`sgi-sn2-l1`).

The functional test ``test_altix4700_prom.py`` (thorough, skipped without
``ALTIX4700_PROM``) runs the image from reset and asserts that the L1 is sent
"Prom starting...", that the PROM counts two CPUs on two nodes, that it lists
the I/O blade's two PCI-X buses and that it prints ``Shell>``. A skipped
functional test is not a pass.

Linux
-----

A Debian 7 root disk (its own 3.14 kernel) booted from a SAS disk to a root
login on ``ttySG0`` with the catalogue's launch: ``node0-flash`` bound to the
file ``qemu-sgi-machine-init`` wrote, the stock PROM as ``-bios``, and the one
disk on ``scsi.0`` with a ``wwn``, then ``fs0:``, ``cd EFI\BOOT`` and
``BOOTIA64.EFI`` at the shell (in one model run; ``uname`` printed the 3.14
kernel and the command ran).

The two Montecito-class types, ``montecito-9050`` and ``montvale-9140n`` (the
:ref:`Altix 350 page <altix350>` rates what the model supplies for them),
booted the same disk the same way: the PROM counted 2 CPUs on 2 nodes and the
kernel brought up 2 CPUs and printed ``altix login:``, in 3 of 3 starts of each
(in model runs; nothing typed at the prompt; ``ia64-montecito-land-2026-12-31``).
``/proc/cpuinfo`` was not read.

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
numbers in the real machine's ``lspci`` listing (*inferred*, as above). The
interface counters stay 0,
because the card model keeps no statistics.

A guest's shutdown ends with ``reboot: Power down`` and a spinning processor
(in a model run).
Linux calls SAL ``0x0200003b`` and spins; SAL 1.54 powers off only a lone node
whose brick letter is ``l`` and otherwise returns (*software expectation*,
:re:`chips software/firmware/snprom/power-down.md#per-machine
@c58b591a175c; software expectation; software`). A 4700's letter is not ``l``
(*inferred*), so the soft lockup after the message is what the PROM leads to,
and the model has no register or controller action for it.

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
one two-processor compute blade. That is a departure of the entry from the
machine, an *approximation*: it lists no cables from the blades to the
routers, no base I/O blade, and the network kind ``bcm5701-ethernet`` for a
BCM5704. A catalogue change that lists the cables the machine builds, the base
I/O blade and the BCM5704 would settle it; what the real blade reports is
*unknown* and the entry cannot settle that. The parts a launch takes from it
(stores, SAS bus, network, console line, PROM) describe the machine as it is
built. The blade has one SHub 2
node, two processors and 2 GiB, and two network interfaces, NI0 and NI1. The
IRU has one L1 and four NUMAlink 4 routers.

- That the node chip of the 4700's compute blades is a SHub 2 is *established*:
  the L1 and L2 Controller Software User's Guide (007-3938-005 printed pages 50
  and 51) lists the C1 and C2 blade types as "SHub 2.x based". It says nothing
  about register behaviour.
- The IRU holds ten blade slots and four routers, each with two ports brought
  out to external NUMAlink 4 connectors (007-4823-001 printed pages 44, 48 and
  53, *established*). A compute blade has two network interfaces: NI0 goes to
  the router board in slot 10 and NI1 to the one in slot 11 (*software
  expectation*, see `The backplane`_).
- That the board name the SHub 2 PROM prints, ``IP65``, names the 4700's
  compute blade is *inferred*, which is why the catalogue's assembly is
  ``ip65``.
- Each router is the NUMAlink 4 router part ``0x239``. That the IRU's routers
  are NUMAlink 4 routers is *established* by the guide. The part number is a
  *software expectation* read from the SHub 2 PROM's chip match. The revision
  the catalogue gives is the model's own choice, an *approximation*. The
  routers' slot numbers count them from 0 in the model's order and name no
  physical position.
- The entry draws no cables from the blades to the routers, though the machine
  has them (see `The backplane`_): the entry has not been brought up to date.
- One L1 serves the IRU, named by rack, type letter and slot (007-3938-005,
  *established*). The catalogue gives it the brick L1's answers, an
  *approximation*, because no IRU controller image is held. The 4700 has no
  hardware L2.
- The machine's configuration, one compute blade and one base I/O blade in
  one IRU, is not a printed system. The 4700 guide asks for at least one base
  I/O blade for every 1,024 processor cores and allows eight in a system
  (007-4823-003 printed pages 50 and 121, *established*; the earlier -001
  says 512 on printed page 44). A system of one IRU needs one: the smallest
  partition is one IRU and each partition needs its own system disk and
  console (007-4633-016 printed page 21), which is *inferred* to mean its own
  base I/O blade. The blade is drawn over slot 0 or slot 5, leaving slot 1
  free for a compute blade (*inferred* from the guide's figures; :re:`chips
  platforms/sn2/altix-4700-iru.md#the-ia-blade-how-many-and-where
  @d7ec8722730f; inferred; spec page`). What the PROM does with no base I/O
  blade is *unknown*. The entry's row is rated *inferred*.
- The PROM is ``shub2snprom.bin`` from snprom 10.54 build 70399 (SAL 1.54), the
  firmware registry entry ``firmware/snprom-10.54/shub2snprom.bin``. It is 12
  MiB mapped at ``0xff400000``. That it is the image for the 4700 is SGI's
  package statement, a *software expectation* that is vendor intent and not a
  boot. No firmware bytes are distributed with QEMU.
- The one store is ``node0-flash``, 4 MiB, starting from the ``shub2-flash``
  image (:ref:`altix4700-flash`). The PROM is the ``boot-prom`` firmware,
  12 MiB, passed as ``-bios``, so no store starts from it. The SAS controller
  is ``scsi.0``, type ``sas``, targets 0 to 7 (the controller model's eight
  phys, an *approximation*; the PROM sets no boot target) with the first disk
  at target 0, where the logins held their one disk (in model runs); every
  disk needs a ``wwn``. The BCM5704
  is listed as the default network, ``eth0``, with the address of ``mac=``; the
  logins above ran without it and the Debian 7 login with it (in a model run).
  The console is the node's L1 line, ``l1``, with no start input.
- Memory is 2 GiB for each node, an *approximation*: SHub 2 memory discovery is
  not read. The default processor is the Madison at 1.6 GHz, also an
  *approximation*; ``montecito-9050`` and ``montvale-9140n`` are the other two
  choices (:ref:`the table above <altix4700-montecito>`). The L1 serves a
  DDR2-style DIMM record so the PROM's bank arithmetic gives 2 GiB (an
  *approximation*; the L1 page has the bytes and the evidence).
- The disk bus is the base I/O blade's SAS controller, ``scsi.0``, with
  targets 0 to 7, one for each of the model's eight ports. QEMU also accepts
  ``scsi-id=8``, but no port leads to a disk there.
- The network card is listed as the BCM570x card of the other Altixes. It is a
  dual-port BCM5704, and only its first port can be connected.
- The Linux guests above are the only ones run; no install has been tried.

Neither the machine nor the entry has a 4700 layout of more than one compute
blade or of more than one IRU. The :ref:`altix450` has an entry of its own.
