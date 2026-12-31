.. SPDX-License-Identifier: BSD-3-Clause

.. _altix330:

Altix 330
=========

The ``altix330`` machine models one SGI Altix 330 module: a SHub 1 on the IP67
node board, one or two Itanium 2 (Madison) processors, an L1 controller and
the PIC that carries the board's base I/O. It builds the node, the L1 and the
PIC from the same models as :ref:`altix350`, and puts the SAS controller
(:doc:`/system/mips/sgi/hardware/mptsas1064`) on PIC head 0 and the DVD-ROM's
SiI680 IDE controller (:doc:`/system/mips/sgi/hardware/sii680`) on head 1. The
board's Ethernet pair is a dual-function BCM57xx whose part is *unknown* (the
BCM5704C is the best fit, *inferred*; see the table near the end), fitted only
when a ``-nic`` names a ``bcm570x``; the USB
controllers are not modelled. The catalogue offers one default network, the
first port, of kind ``bcm5701-ethernet``, the label every ``bcm570x`` adapter
carries though this one is a BCM5704, so a launcher supplies that ``-nic``; a
second port needs a second ``-nic user,model=bcm570x`` of your own. A ``-drive if=ide,media=cdrom`` is
the PROM's DVD; a SLES 9 installer kernel read it by PIO (in one model run,
:ref:`altix330-linux`). The catalogue lists the SAS controller as a disk
adapter and the SiI680's primary channel as an ``ide`` adapter
(:ref:`altix330-disks`) and lists ``linux`` as its guest: an installed RHEL 5.11
disk boots through the launcher (:ref:`altix330-linux`).

Behaviour that no source describes is an *approximation* or *inferred*. The
table near the end of the page lists the parts that are left out and why.

Sources
-------

The Altix 330 System User's Guide (SGI 007-4790-001, printed pp. 39, 40, 47,
70, 74, 76, 78 and 79) is the document source. The chips repository's page
``platforms/sn2/altix-330.md`` (commit ``700b9bdd``) records what the guide
prints and a 2005 Linux boot console from a real module. The L1 brick-type
table is from the sysco repository's ``software/firmware/l1/sn2-brick-packages.md``
(commit ``3a634e2``). The firmware is the one the Altix 350 runs, described
on :ref:`altix350`.

A chips page cited without a commit of its own is as of ``0915cc84``, except
``software/firmware/snprom/efi-qlogic.md``, which is as of ``a5d52987``.

The module
----------

.. list-table::
   :header-rows: 1

   * - Fact
     - Rating and source
   * - One node on an IP67 board, its chip labelled "SHub 1.2 ASIC"
     - The label is *established* (the guide's Figure 3-4, p. 76).
   * - The node runs the SHub 1 firmware image
     - *software expectation*: SGI's package statement for the SHub 1 firmware
       image lists the 330, which is vendor intent. No boot of a 330 on that
       image has been observed.
   * - One or two processors, up to 16 GB on four or eight DIMMs
     - *established* (guide p. 70, p. 78). The model takes ``-smp 1`` or
       ``-smp 2`` and exactly 2 GiB, an *approximation*: the guide names no
       smaller size and no source gives a 330's default.
   * - Madison 1600 MHz processor
     - *approximation*: no source names the 330's clock.
   * - The SHub's revision field reads 3
     - *inferred* for a SHub 1.2: the nodes of a real Prism, which Linux lists
       as ``SHub_1.2``, read revision 3. That a 330 has a SHub 1.2 is
       *inferred*.
   * - Memory, processors and flash are the node's
     - The node is the one :ref:`altix350-sn2-node` describes. That the 330's
       node board has its own flash is *inferred* from the 350's.

The model refuses direct kernel loading, any ``-m`` other than 2 GiB and
``-numa``. Firmware comes from ``-bios`` (a 6 MiB image) or from a bound
``node0-flash`` of 8 MiB, which holds the PROM itself, so ``-bios`` beside it
and ``-drive if=pflash`` beside it are refused, as on :ref:`altix350`. With
neither, the machine refuses to start, except under qtest, where the flash
starts erased and nothing runs from it. The catalogue's storage entry for
``node0-flash`` is 8 MiB: a store of another size is refused by the flash
itself.

.. _altix330-l1:

The L1
------

The machine has one ``sgi-l1-sn2`` link, on the node's 16550, at rack 1, bay 1
and partition 0 (an *approximation*, as on the 350), with brick type ``M``.

- The letter is a *software expectation*: the L1 firmware's brick-type table
  lists ``M`` for the IP67 board, read as a string, and SAL 5.04's type test
  compares with ``m`` and folds it to ``c``. That a real 330's L1 reports it is
  *inferred*; no capture exists.
- Every other answer is the Altix 350 model's, read from a brick L1 and an
  *approximation* for the 330: the L1 firmware's IP67 routines have not been
  read.
- The guide says the L1 operates in an emulated L2 mode and needs no separate
  L2 controller (p. 47, *established*). The model has no L2. The PROM's L2
  probe gets a non-zero status, which the PROM reads as "no L2" (*software
  expectation*, as on the 350).

The PIC and its buses
---------------------

Figure 3-4 draws a PIC with two buses: B0 at 133 MHz PCI-X and B1 at 66 MHz
PCI (*established*, as drawn), and a 1200 MB/s link between the SHub's II block
and the PIC (*established*, as drawn). The model joins the PIC to the SHub's
XIO port as the 350's riser PIC is joined, in small windows 0 and 15 with the
same compatibility profile (*inferred*: both are drawn straight to the SHub).
B0 is head 0 of the PIC and B1 is head 1 (*inferred* from the figure's two
buses and the PIC's two heads). Which Linux bus number belongs to which head
is *inferred* too: bus ``01`` for B0 (where the console puts the LSI part) and
bus ``02`` for B1 (where it puts the Broadcom part) follow the figure's
placement of those parts, not a PIC register.

Head 0 carries the SAS controller at device 1 and head 1 the SiI680 at device
4 (*approximation*: the number is its device number on bus ``d1``, not a PIC
slot; the head is *inferred*); every other slot is empty. A
configuration read of any other device or function on either head completes
with all ones, which is the PIC model's rule for an empty slot and an
*approximation* here, since no source says what a 330's PIC returns.

What the board carries behind the PIC is known only in part:

.. list-table::
   :header-rows: 1

   * - Part (Figure 3-4)
     - What is known
     - In the model
   * - LSI SAS/SATA controller, B0
     - An LSISAS1064 at ``0000:01:01.0`` on the ``mptbase`` driver
       (*observed*: a 2005 Linux boot console from a real module, as
       recorded in chips ``700b9bdd``). Its PCI ids
       (``1000:0050``) are *inferred* from Linux's tables.
     - Present at device 1 of head 0 as the ``mptsas1064`` type, the tree's
       ``mptsas`` SAS1068 model under the 1064's PCI identity, plus the IOC Page 0
       NV store size and BIOS Page 1 the PROM's driver needs. Several values it
       reports differ from the real part's, an *approximation* each; the
       device page lists them.
   * - Broadcom dual GigE, B1
     - Two functions of one device at ``0000:02:01.0`` and ``.1`` are
       *inferred* from interrupt lines; no driver line names the part. Its
       part and ids are *unknown*.
     - With a ``-nic ...,model=bcm570x`` (a second ``-nic`` gives the second
       port), the dual-function ``bcm570x`` of
       :ref:`sgi-bcm570x-5704` at device 1 of head 1: INTA to PIC input 0 and
       INTB to input 4 by the PROM's rule (*inferred*), on a conventional PCI
       bus (*inferred*). The device and its ids are an *approximation*. Each
       function's station address loads from the part's NVRAM at power-up
       (*software expectation*, see the device page).
       Without a ``-nic`` the slot is empty.
   * - NEC USB host, behind a bridge on B1
     - Three functions at ``0000:d0:02.0``, ``.1`` and ``.2`` are *inferred*
       from interrupt lines. Its part and ids are *unknown*.
     - Absent.
   * - Silicon Image PCI-to-IDE, behind the other bridge
     - A SiI680 at ``0000:d1:04.0``, revision 2, base clock 133, driving the
       DVD-ROM (*observed*, same console). Its ids (``1095:0680``) are a
       *software expectation* (the PROM matches them). The device page
       (:doc:`/system/mips/sgi/hardware/sii680`) is the contract, in two
       stages: what the PROM touches, then what a Linux driver needs.
     - Stages 1, 2a and 2b are present at device 4 of head 1 (*approximation*,
       head *inferred*), as the page says, with a ``-drive
       if=ide,media=cdrom,index=0`` as the DVD-ROM on its primary master and no
       drive otherwise. 2c (configuration registers, BAR 5) is not built.
   * - Two PCI-to-PCI bridges, to the 33 MHz segments
     - Bridge parts *unknown*. The two segments are buses ``d0`` and ``d1``
       in the console; the numbers are Linux's, not the PIC's.
     - Absent. A bridge is a device with ids of its own, and none is held.

The PIC's device numbers and interrupt wiring on the 330 are *unknown* beyond
the SAS controller's device 1 (*observed*). The SiI680's device 4 is the number
on bus ``d1`` and so an *approximation* of its PIC slot. Head 0's INTx lines
are joined by the PROM's rule for the Altix 350's PIC, which is *inferred* for
the 330's (slot 1's INTA reaches input 0). Head 1's lines are joined by the
same rule, which puts the SiI680's INTA on input 3 (*inferred*, and an
*approximation* for a device behind a bridge). No other device id is fixed in
the model; a capture of a module's PCI space must supply each one.

.. _altix330-disks:

Disks and the guest
-------------------

The catalogue lists two disk adapters: the SAS controller's bus
``scsi.0``, with boot target 1, and the SiI680's channel ``ide.0``. The
PROM's EFI shell boots a disk through the disk's own loader. The recorded
guest is one distribution: RHEL
5.11 for Itanium, installed once from its DVD by a hand-typed launch and then
booted to a login prompt three times through ``run linux``
(:ref:`altix330-linux`). Other kernels are not claimed.

.. list-table::
   :header-rows: 1

   * - Fact
     - Rating and source
   * - Targets 0 to 3, one disk per phy
     - The part's four phys are *established* (LSI's host adapter guide, as
       the device page cites it). How many the board wires out, and which phy
       holds a 330's system disk, is *unknown*. The model's bus takes targets
       0 to 7, so the other four are left out of the description.
   * - Boot target 1
     - *approximation*: the family's convention for a disk the PROM boots,
       not a fact about a 330.
   * - IDE channel ``ide.0``, unit 0
     - The catalogue lists the SiI680's primary channel as an ``ide``
       adapter with the one target the model takes: the machine claims only
       an ``if=ide`` CD-ROM at index 0, so the secondary channel, unit 1 and
       any hard disk are left out. A DVD there carried the RHEL 5.11
       install (in one model run, hand-typed launch). No
       boot target: the PROM boots the SAS disk.
   * - Bus type ``sas``
     - The catalogue types the bus ``sas``: a launcher gives each disk on it a
       non-zero ``wwn``, its SAS address. This is seen in one model run, by a
       hand-typed launch: the RHEL 5.11 installer
       listed no drive with the address 0 and listed ``sda`` with
       ``wwn=0x5000c50012345678``. A driver dropping a phy whose attached
       address is 0 is a *software expectation* (mainline ``mptsas``); a
       real 330 disk's address is *unknown*. The launcher derives the default from
       the disk file's path, and the installed disk booted with it
       (in a model run, :ref:`altix330-linux`).
   * - Disk vendor ``ATA``
     - *observed*: the 2005 console prints an ``ATA`` vendor for the disk,
       a SATA drive behind the controller, and the product ``HDT722525DLA380``
       and revision ``A80A`` (*observed*, one console). The model's disk
       answers INQUIRY with QEMU's default vendor and product unless the user
       binds the vendor with ``--disk FILE,vendor=ATA``; QEMU's ``scsi-hd``
       also has ``product`` and ``ver`` properties. No default is listed.
   * - Linux on the model
     - in a model run: a login in 3 of 3 runs of an installed RHEL 5.11 disk
       through the launcher, and in 6 of 6 earlier runs with a hand-rebuilt
       SLES boot image. :ref:`altix330-linux` has the runs and their limits.
   * - "Not configured at 133 MHz"
     - in a model run: the PROM's own diagnostic of the controller prints it. The
       model's configuration space has no capability list and so no PCI-X
       capability (*approximation*; the real part is PCI-X, *established* by
       Figure 3-4's bus label). The PROM published the disk and Linux
       attached the driver regardless (in a model run), so the model got that
       far without it.

.. _altix330-numalink:

NUMAlink
--------

The module has one NUMAlink 4 connector. Both figures draw it on the SHub's NI1
with NI0 left unconnected (guide pp. 74 and 76, *established* as drawn; the
text calls the port NUMAlink-4 and Figure 3-4 labels it "NUMAlink 3/4", which
the guide does not explain). The lone module leaves both ports uncabled, so
neither reports a link and no packet leaves. Joining two modules is not
modelled.

Running the PROM
----------------

The stock SHub 1 PROM image (SAL 5.04, SHA256
``51ccf9ad830b85ee6c88d6d73d2512322a86454e63db51c57454679283a34617``) runs
from reset to the EFI shell prompt with ``-smp 1`` and 2 GiB (in a model run: one
run, which took 28 s of wall time to reach ``Shell>`` on a loaded host). The
console shows the SAL banner, a line that it found an I/O brick attached to the
module, the memory and processor tests, ``Found 1 objects (1 chipsets, 0 routers, 0 iochipsets)``, the local I/O
discovery, the runtime and EFI loads, a topology table with one PCI segment for
each of the PIC's two buses, the generated ACPI tables, the boot menu and
``Shell>``. Nothing was typed at the shell, and ``-smp 2`` was not run. A second run, started
by a launcher from the catalogue, reached ``Shell>`` the same way
in 74 s on a host at load 167 (in a model run).

With a SAS disk on the controller the stock PROM publishes it (in a model run,
one session with a draft of the catalogue that lists the SAS controller as
the disk adapter): ``map -r`` lists
``fs0:``, ``fs0:`` and ``ls`` work, and ELILO's default entry loads the
``sn2`` kernel and initrd. The stock initrd then stops with "No root device
found", as it loads no driver for the controller, so that session reached no
login. :ref:`sgi-mptsas1064-run` has the details.

.. _altix330-linux:

Linux
-----

An installed RHEL 5.11 disk (kernel 2.6.18-398.el5) booted to ``login:`` in 3
of 3 runs through ``run linux``, with the stock PROM, one processor and 2 GiB
(in a model run). The launcher typed ``fs0:``, ``cd EFI\redhat`` and
``elilo.efi linux console=ttyS0,38400n8 console=ttySG0,38400n8``. The first two runs used one disk
path and the launcher's default ``wwn`` ``0x3cb779aed2d9c553`` although their
emu-ids differed, and ``mptsas`` attached that SAS address as ``sda`` (21475
MB). The third passed ``wwn=0x5000c50012345678`` and also reached the login. The
runs took about 11 to 12 minutes at a host load of 200 to 400. They do not
cover a copy of the disk under another path (it gets another address), a
second disk, target 1 or the install through the launcher, and the console
showed ``timer tick before it's due`` lines (83, 1 and 8 in the three runs; none was
traced, so their cause is unknown; the Altix 350 page's Guest time section
explains part of one 350 boot's lines). The disk was installed once by a hand-typed launch (725
packages, 3 h 15 min).

With two processors the Debian 7 guest can stop at the end of the login
prompt, until a Return or other console output: the guest's console driver
reads the UART status before it takes its lock, and the PROM drops a chunk
another processor hands it in that window. The race is the guest's and the
PROM's, and the model loses nothing (:ref:`altix350`, the console chunk row;
:ref:`altix3000`, "Open"). With nothing sent to the console, 8 of 15 starts
stopped before the model speedups and 0 of 16 after them (an earlier set had
11 of 74 on three configurations); 16 starts do not exclude a rate of several
percent, and the shorter window makes the race rarer, not absent. With one
processor it did not stop in 10 starts. The launcher's ``--wake-after`` sends
one Return (evidence ``ia64-speed-2026-12-31``).

Linux login in 6 of 6 earlier model runs on the 330 with a hand-rebuilt boot image,
not installed from media (the first with an in-guest initrd rebuild, five with
the initrd copied into the boot partition of the same disk), one processor,
ELILO default entry ``sn2``. The six runs show that the SAS path works and
nothing more. They predate the SiI680 and were not rerun with it. Each
run booted the stock PROM to ``Shell>``, typed ``fs0:``, ``cd efi\SuSE`` and
``elilo.efi`` and nothing at ELILO's prompt, so its default entry ``sn2``
started after the 5 s timeout. The kernel line was ``root=/dev/sda3
console=ttyS0,38400n8 ide=nodma maxcpus=1 ro``. The guest is SLES 9 SP3 with
ProPack 4 SP3, kernel 2.6.5-7.244-sn2.

The stock installed system does not boot as it is. Its initrd lacks the Fusion
MPT modules (in a model run: an inventory of its contents found none of the five MPT
modules). The MPT drivers are modules in this kernel, ``FUSION_SAS=m``, and
``mptsas`` needs ``mptscsih``, ``mptbase`` and ``scsi_mod``.
``scsi_transport_sas`` does not exist in this kernel, only
``scsi_transport_fc`` and ``scsi_transport_spi`` (in a model run, from the guest's
``/boot/config`` and its modules). Both disks carry an initrd that loads them:

- The initrd file comes from the in-guest ``mkinitrd`` step, run on a copy of
  the image booted on the :ref:`altix350` model, with ``mptbase``,
  ``mptscsih`` and ``mptsas`` in the initrd's module list. It is not
  published, and the disk is therefore deterministic only from the saved initrd
  onward.
- The first run's disk is the copy that step ran on. The other five used a
  copy of the stock image with the saved initrd written over the boot
  partition's file with ``mcopy -m``. Doing that twice gave byte-identical
  disks (in a model run). The two disks are not byte-identical, since the
  in-guest step also rewrote files on the root partition. ELILO reads only the
  boot partition's copy. Neither disk is published.

The fault was the installed system's initrd, not the install media. The boot
initrd of the SLES 9 SP3 GM CD1 installer (``SLES-9-SP-3-ia64-GM-CD1.iso``,
SHA256
``bb6d5e3167ffd089ebafe6831afb544070bab528516bb4a0609699290f6bc0fe``) has
``mptsas``, with a PCI alias for ``1000:0050``, the SAS1064 (in a model run: the
initrd's module aliases were read, and the installer was not booted on the
model). An install from that media would therefore start from an initrd that can
see the controller. The RC5 CD1 (pre-release base) lacks it: its initrd has
``mptbase`` and ``mptscsih`` but no ``mptsas`` (in a model run, module names only).
The installed system above was built from the RC5 base discs and then updated
to SP3.

Every run printed the controller's banner, attached the disk at ``scsi0``
channel 0, id 1, lun 0, found three partitions, mounted the root file system
and reached ``linux login:``. The commands typed after the login were at least
``uname``, ``cat /proc/scsi/scsi``, a 16 MiB ``dd`` read of ``/dev/sda`` and a
``dmesg`` filter (the first run typed them on one line that also ran
``mount | head -2`` and ``grep -c ^processor /proc/cpuinfo``). All completed.
The five later runs then powered down cleanly, and their consoles hold no oops,
panic, ``BUG:`` or call trace. The time from ``Shell>`` to the login prompt in
those five was 312, 354, 295, 254 and 255 s, a mean of 294 s. The first run's
login came about five minutes after ELILO started. The host's load average was
67 to 135, so the times are loose.

What the runs do not cover: one source tree, one disk family and
one processor (``maxcpus=1``: ``-smp 2`` was not tried). The runs had no
``-nic``, so nothing probed one and no ping ran. Nothing was done past the login prompt
beyond those commands, and no deliberate write test: the guest mounted the root
partition read-write, so boot and login did write to the disk. The runs show
what the model does. They do not show that a real 330 boots this disk.

An installer boot from the DVD, with the SiI680's interrupt wired: the SLES 9
SP3 CD1 installer (the ISO above) booted from the model's DVD-ROM with the
stock PROM and one processor. The kernel found ``hda`` on irq 61 and the run
was PIO: no SET FEATURES and no write to BAR 4 offset 0 or 4. "Starting
hardware detection" printed 129 s of wall time after the loader started, on a
host at load 180 to 380 (in one model run), so ``insmod ide-cd``
returned (*inferred*); the stage 1 controller printed the banner and nothing
more in 5 minutes on a similar host. The installer then reached its menus, but
its search for the disc reported "Could not find the SUSE LINUX Enterprise
Server 9 Installation CD"; the cause is *unknown*. After the run, head 1's
interrupt enable had bit 3 set (in a model run). That the kernel set it is
*inferred*, as the register was not read before the kernel started, and it does
not show a real 330 does.

The "I/O brick" line, and the brick class the topology table gives both PIC
segments, are not facts about a 330. They follow from the SHub model's link
status bit 13, which the model sets because the node's riser PIC is linked as an
XIO peer, as for the Altix 350 (an *approximation* here). The guide puts the
330's base I/O on the node board (*established*), so what its console prints at
those points is *unknown*.

What the PROM complains about on the way is seen in the same model run, and
none of it stops it:

- It prints a failed status read for each NUMAlink port, "Hub got HW err
  accessing rtr", because neither port has a peer. It notes that no NI port is
  up.
- It twice reports that it could not read board information for the node and
  warns that it cannot retrieve the system serial number. The L1 model answers
  the board information request with an empty area.
- It reads the configuration space of devices 1 to 4 on both heads of the PIC
  and takes the all-ones answer for an empty slot. It touches no other device.
  This was seen in the run before the SiI680 was fitted. With it fitted
  the PROM finds the controller at device 4 of head 1 on the model
  (:ref:`sgi-sii680`).

With ``-d unimp,guest_errors`` the run also logs the SHub's and the L1's usual
approximations, the PIC's unmodelled widget registers, one store to an
unnamed SHub register that raises a PIO write error, and the processor
model's unimplemented machine registers. No log line names a device the
machine lacks. Whether the same lines appear on a 350 run was not compared.
Whether the PROM's console on a real 330 differs is *unknown*: no capture of
one is held.

Model limits
------------

- No USB controller and no bridges: see the table above. The Ethernet pair
  is present only with a ``-nic``; the launcher adds one for the first port
  only. The IDE
  controller is stages 1, 2a and 2b (2c, the configuration registers, is not
  built) and takes one ATAPI CD (``-drive if=ide,media=cdrom,index=0``),
  refusing any other ``if=ide`` drive. The
  SAS controller takes ``-drive if=scsi`` disks, and the catalogue lists
  its bus (:ref:`altix330-disks`).
- No L2, and the L1's answers are the 350's (*approximation*).
- One module only, and no NUMAlink peer.
- Only one processor has run. ``-smp 2`` builds, and no firmware has been
  tried on it.
- ``emu-id`` and ``mac`` are accepted and range-checked, as on the Altix 350,
  so a launch can give them. The first Ethernet port takes ``mac``, and the L1
  takes no serial from them, so the PROM's warning that it cannot
  retrieve the system serial number stays (*approximation*; a real 330's
  identity record would settle it). ``serial`` and ``hostid`` are not taken.

Reset
-----

A machine reset enters the L1 first and the SHub after it, and holds the
processor once (in a model run; ``tests/qtest/sgi-altix330-test.c`` reads the order
from the ``resettable_phase_enter_exec`` and ``resettable_phase_hold_exec``
trace events). The L1 is on no bus, so the board registers it for reset itself,
ahead of the system bus. The processor is on no bus either, so the node
registers it the same way after realizing it; it is also reset once at realize
(in a model run: one ``cpu_reset`` event, before the first machine reset). The L1
has only an enter method and the SHub only a hold method, so the L1's reset
action runs before the SHub's whichever order the two are registered in
(*inferred*, from the order the three reset phases run in). The order on a real
330 is *unknown*. A reset clears the processor's state whole and puts ip at
``0xffffffb0``, Madison's reset entry (*inferred*; the vector was already the
model's choice). The clearing is checked on the Altix 350 and 3000, which share
the node.

Tests
-----

``tests/qtest/sgi-altix330-test.c`` starts the machine with no firmware, under
qtest, and checks that it builds with an erased flash; that ``SH_SHUB_ID`` reads
revision 3 locally and through the global window and that ``SH_SCRATCH2``
carries the L1's identity; that ``-smp 2`` gives the node two processors; that
the L1 answers the module and slot requests with brick type ``M`` through the
node's 16550; that every function of every device on both PIC heads but the
SAS controller's and the SiI680's reads all ones; that the controller's
identity, registers, doorbell handshake, configuration pages, DMA and interrupt
behave as its page says; that neither NUMAlink port reports a link; that
``emu-id`` and ``mac`` read back; that a machine reset enters the L1 first and
holds the processor once; and that ``-smp 3``, ``-numa``, ``-m`` of another
size, an ``emu-id`` over 4095, a multicast ``mac``, a ``serial``, a short
``-bios``, ``-bios`` beside a bound flash, a flash drive beside a bound flash,
an ``if=ide`` drive that is not a CD at index 0, a CD at index 1 and a start
with no PROM outside qtest are refused.
``tests/qtest/sgi-altix330-sii680-test.c`` covers the SiI680, its interrupt and
head 1's INTx wiring.
``tests/functional/ia64/test_altix330_prom.py`` runs the stock PROM when
``ALTIX330_PROM`` names it.

.. _altix330-open-rows:

Open rows
---------

Each row is a statement this page rates *approximation* or *unknown*, with
where its evidence stands: "cited" names a source (chips paths are from the
root of the chips repository, at ``0915cc84``), "reached" says a recorded boot
takes the path, and a row with no source says what would settle it.
Manufacturer-only fields no supported guest reads stay deferred until one
does.

.. list-table::
   :header-rows: 1
   :widths: 28 12 60

   * - Row
     - Rating
     - Disposition
   * - 2 GiB memory, ``-smp`` 1 or 2
     - *approximation*
     - Cited for the range only: the guide gives 16 GB on 4 or 8 DIMMs (chips
       ``platforms/sn2/altix-330.md``). The default size is the
       model's; every boot uses it. A memory line from a 330 console
       would settle it; none is held.
   * - Madison at 1600 MHz
     - *approximation*
     - The 330 guide names no clock. The 350 guide revision -002 lists 1.5
       and 1.6 GHz parts (chips ``platforms/sn2/altix-350.md``), so
       1.6 GHz is a clock this family shipped, not one shown for the
       330. Every boot uses it.
   * - SHub revision field reads 3
     - *inferred*
     - The SAL 5.04 runtime names revision 3 "SHub 1.2" and revision 2 "SHub
       1.1" (*software expectation*: read from the firmware image),
       and Figure 3-4 labels the 330's chip "SHub 1.2 ASIC" (chips
       ``devices/shub/README.md``, revision paragraph). That the two
       agree is the chips page's own inference. This is the 330 only:
       no source gives the revision of a 350's chip, so the 350 and
       SHub pages rate the same 3 *approximation*. The existing qtest
       reads revision 3.
   * - Revision a real SHub 1.2 reports
     - *inferred*
     - The same evidence gives 3, by the runtime's name table (*software
       expectation*). Only the mapping, not a register capture, backs
       it.
   * - L1 link at rack 1, bay 1, partition 0
     - *approximation*
     - Cited: the PROM takes the rack from ten bits of the module word and
       requires a bay below 256; a blank L1 answers 0 and the brick type
       (chips ``software/firmware/snprom/l1-requests.md``, request 3,
       inferred). The 330's node board is the IP67 (guide
       007-4790-001, Figure 3-4, p. 76, established), and request 3's
       type letter is M if the board record names IP67 (inferred, from
       the sysco brick table). The 330's rack and bay values are
       unknown; the 1 and 1 are the model's. A 330 L1 image or a
       published 330 console capture would settle them (chips
       ``software/firmware/snprom/l1-requests.md`` (section "Altix 330
       L1: what the held documents settle", ``0915cc84``)).
   * - Other L1 answers copied from the 350
     - *approximation*
     - Every boot reaches the answers. Whether the 330's L1 answers each
       request as the 350's ARM 1.62.1 does is unknown, and the 350's
       answers are not evidence for the 330 (chips
       ``software/firmware/snprom/l1-requests.md`` (section "Altix 330
       L1: what the held documents settle", ``0915cc84``)). A 330 L1
       image or a published 330 console capture would settle it.
   * - SiI680 at device 4 on bus ``d1``
     - *approximation*
     - Cited: the 2005 console puts it at ``0000:d1:04.0``, rev 2, driving
       the DVD-ROM (chips
       ``platforms/sn2/altix-330-onboard-devices.md``, observed). Only
       its PIC slot is the model's.
   * - Empty PIC slots read all ones
     - *approximation*
     - Cited: the PROM's protected read survives either an all-ones reply or
       a contained machine check (chips ``devices/pic/README.md``,
       ``0915cc84``, a software expectation); what a 330's PIC returns is unknown. Same row as
       the 350's.
   * - LSI controller values differ from the real part
     - *approximation*
     - Cited: the part and its ids are a software expectation from the console and the
       Linux drivers (chips ``devices/lsisas1064/README.md``, no data
       sheet held). The values that differ are listed on the device
       page; a ``/proc/mpt`` capture would settle them.
   * - Broadcom GigE part and ids
     - *unknown*
     - Cited: BCM5704C (``14e4:1648``) leads, inferred and weak (chips
       ``platforms/sn2/altix-330-onboard-devices.md`` and
       ``devices/bcm5704/README.md``). Modelled as that part with the
       ids above, an *approximation* until a 330's ``lspci`` is held.
   * - NEC USB part and ids
     - *unknown*
     - Cited: µPD720101, ``1033:0035`` and ``1033:00e0``, inferred from three
       functions (chips ``devices/upd720101/README.md``). Not modelled
       (the table above lists it as absent).
   * - SiI680 at device 4 of head 1, stages 1, 2a and 2b
     - *approximation*
     - Cited: chips ``devices/sii680/README.md``; stage 2b is built and
       tested (``sgi-altix330-sii680-test``). Only stage 2c is
       missing, a *software expectation* from ``pata_sil680``.
   * - PCI-to-PCI bridge parts
     - *unknown*
     - Cited: bridge parts, device numbers and interrupt rotation are unknown
       (chips ``platforms/sn2/altix-330-onboard-devices.md``, what is
       still unknown). Not modelled, and no boot reads one: the model
       puts the devices on the heads directly.
   * - PIC device numbers and wiring beyond the SAS controller
     - *unknown*
     - Cited: the console fixes the device numbers (LSI 1, Broadcom 1 on bus
       02, NEC 2 on ``d0``, SiI680 4 on ``d1``) as readings of the
       capture. The slot behind each bridge is the open part.
   * - SiI680 device 4 as its PIC slot
     - *approximation*
     - Cited as the row above: the number is the device on bus ``d1``, behind
       a bridge whose own device number the console does not give.
   * - SiI680 INTA on PIC input 3
     - *approximation*
     - The hardware input is *unknown*; input 3 is the model's choice. Chips
       puts a device behind a bridge on pin ``d_bridge - 1`` (pin 1
       for a bridge at device 2, pin 2 for device 3), not on its own
       device number. Figure 3-4 draws two 33 MHz PCI bridges, the NEC
       behind one and the SiI680 behind the other, with no device
       numbers (*established*; chips
       ``platforms/sn2/altix-330-onboard-devices.md``, section "The
       two bridges on head 1: held-document check", ``0915cc84``).
       Input 3 would need a bridge at device 4, which no source shows.
       A 330 boot log with bridge lines or a klconfig dump would
       settle it.
   * - Phys wired out; which holds the system disk
     - *unknown*
     - Cited: four phys, one disk (chips ``devices/lsisas1064/README.md``);
       the wiring needs ``/proc/mpt`` or ``lsscsi -t`` output, none
       held. The guest sees the one disk the user binds, so a
       different wiring changes nothing it can observe.
   * - Boot target 1
     - *approximation*
     - A model choice that every boot uses; the PROM boots whatever the EFI
       shell names. No 330 capture shows the target. Test that would
       settle it: a 330's ``lsscsi``.
   * - Real 330 disk SAS address
     - *unknown*
     - No source held. The model derives one and the guest takes any non-zero
       address (*software expectation*, mainline ``mptsas``), so a
       different value changes nothing it can observe.
   * - Disk product string and revision
     - *observed*
     - The 2005 console prints the disk as ``ATA HDT722525DLA380 A80A``:
       vendor, product and revision (chips
       ``devices/lsisas1064/README.md``, the console lines of the
       first bringup, ``0915cc84``). One console; another 330 may
       carry another disk. The model's disk answers with QEMU's
       default product unless the user binds its ``vendor``,
       ``product`` and ``ver`` properties, so the model's own value is
       an approximation; no default is listed.
   * - No PCI-X capability on the controller
     - *approximation*
     - Cited: the PROM's diagnostic reads a PCI-X status dword at config
       ``0x6c`` and passes on bit 17 (chips
       ``software/firmware/snprom/efi-lsisas.md``, section 1,
       a software expectation); the capability at ``0x68`` is inferred. Only the
       PROM's ``drvdiag`` reaches it, not a boot to Linux, and a
       manufacturer-only diagnostic field stays deferred until a
       supported guest reads it. A qtest reading ``0x6c`` would settle
       it.
   * - Cause of the installer's disc-search failure
     - *unknown*
     - Not reached by a supported guest: the SLES 9 installer is not the
       claimed guest (RHEL 5.11 is), and the run predates stage 2b of
       the SiI680. Not rerun. A rerun of the installer boot on the
       current model would settle it.
   * - I/O brick line and class from SHub link bit 13
     - *approximation*
     - Cited: the PROM reads bit 13 of the II link register as an I/O brick
       attached (chips ``devices/shub_ii/README.md``, a software expectation).
       That the real 330 sets it for its onboard PIC is the inference.
   * - What a real 330's console prints at those points
     - *unknown*
     - No source: the only 330 capture is a Linux log, not a PROM console
       (chips ``platforms/sn2/altix-330.md``). The model's PROM
       console is what every boot prints.
   * - Whether a real 330's PROM console differs
     - *unknown*
     - As the row above. Not settled by evidence held.
   * - L1 answers copied from the 350; no L2
     - *approximation*
     - Cited: the guide says the 330's L1 runs in emulated L2 mode (p. 47,
       established). What the emulated L2 returns to the PROM probe at
       ``0x1ffff003`` is unknown, and the 350's answers are not
       evidence for the 330 (chips
       ``software/firmware/snprom/l1-requests.md`` (section "Altix 330
       L1: what the held documents settle", ``0915cc84``)). A 330 L1
       image or console capture would settle it.
   * - Serial-number warning stays
     - *approximation*
     - Cited: the PROM accepts status 0 and one 8-character string, and an L1
       with an empty serial answers -104, which is what the model answers
       (chips ``software/firmware/snprom/l1-system-serial.md`` at
       ``2f9dc46508b2``, a software expectation; *established* there).
       The warning is what a blank L1 produces. The L1 firmware's letter for
       type ``M``, the 330's IP67 board, is ``T`` and a real 330's digits are
       unread (the same page, section 4, *established* there). Filling in a
       serial would invent the digits.
   * - Reset order on a real 330
     - *unknown*
     - No source. The model's order (L1 then SHub, processor held once) is
       checked by a qtest from trace events; hardware reset order has
       no held evidence.
