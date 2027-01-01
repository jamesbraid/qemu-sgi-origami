.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-visws-board:

=====================================================
SGI Visual Workstation 320 and 540
=====================================================

The Visual Workstation 320 and 540 are IA-32 workstations that SGI sold in
1999 and 2000 with Windows NT. They are built from SGI's own system chips
(:ref:`sgi-visws-cobalt`, :ref:`sgi-visws-lithium` and the Arsenic display
chip, :ref:`sgi-visws-arsenic`) and standard PC parts: an Intel PIIX4 and a National Semiconductor
NS87307 Super I/O. The firmware is an ARC-style PROM, not a PC BIOS. This
page covers the machine as a board: its address map, topology, interrupt
wiring, board-level devices and what the PROM expects of them. The chips
have their own pages, and so has the rendering engine
(:ref:`sgi-visws-rendering-engine`). How a machine is started, with ``-M <machine>``, belongs to the
running pages.

.. seealso::

   Chip pages: :ref:`sgi-visws-cobalt`, :ref:`sgi-visws-lithium`,
   :ref:`sgi-visws-arsenic`, :ref:`sgi-visws-rendering-engine`,
   :ref:`sgi-visws-video-io`, :ref:`sgi-visws-jack`,
   :ref:`sgi-visws-ieee1394`. Option cards: :ref:`sgi-visws-da1100`,
   :ref:`sgi-visws-qlogic-isp1080` and the SD1100 section of
   :ref:`sgi-visws-jack` (:ref:`sgi-visws-sd1100`).

.. _sgi-visws-sources:

Sources and ratings
===================

This section holds what the Cobalt and Lithium pages share. Facts carry the
six ratings of :ref:`sgi-ratings`. Statements about "the model" set what
the device models and the machine implement. Where the model differs from a
source, both values are given and the model's is an *approximation*. A
behaviour no source describes is an *approximation* or *unknown*, and the
table at the end of each page lists each with what would settle it.

- The chips repository (``github.com/jamesbraid/chips``) at commit
  ``3bed10c1d586``: ``platforms/visws/README.md``,
  ``platforms/visws/boot-and-detection.md``,
  ``platforms/visws/interrupts.md``, ``platforms/visws/documents.md``,
  ``platforms/visws/boards-320-540.md``, ``devices/cobalt``,
  ``devices/lithium``, ``software/firmware/visws/firmware.md``,
  ``software/firmware/visws/boot-path.md``, ``software/visws/nt-hal.md`` and
  ``software/visws/emulator-requirements.md``. They record what SGI's Linux
  platform code for the machine (kernels 2.2 to 3.14, "Linux"), SGI's Windows
  NT 4.0 hardware abstraction layer revision 1.3 (the "HAL"), SGI's drivers
  and the system firmware (the "PROM") do.
- The chips repository's ``software/visws/hal-builds/xp-2223.md`` and the
  ``HR-PWR-05`` row of ``software/visws/hal-requirements.md`` at chips
  ``88df3b2a``: the reading of the pre-release Windows XP build 2223 HAL and
  its comparison with the Windows 2000 SP4 and NT 4.0 HALs.
- The cobalt repository (``github.com/jamesbraid/cobalt``) at commit
  ``1cc0cc99f375``: the graphics windows, and the hardware export of one
  running 320 that ran PROM 1.1005 (the "registry export").
- *Silicon Graphics 320 Visual Workstation Owner's Guide*, 007-3701-001,
  and *540 Owner's Guide*, 007-3882-001 (the "guides"), and SGI's release
  notes for PROM 1.1005 as reposted to Usenet.

Review. The chips HAL pages have had independent review
(``software/visws/nt-hal.md``, its Review section, and chips commit
``2ccd2f20``). So has the reading of PROM 1.1005 from reset to the loader
hand-off (chips commits ``ce7405d8``, ``a0abb8ad`` and ``be15d5ab``) and the
audio page (``15ebb063``). The PROM was first run on the model after that
review (see "Firmware start and hand-off"), and "Gaps in this
trace" in ``software/firmware/visws/boot-path.md`` lists the routines not read. The
chips HAL hot-path page (``software/visws/hal-hot-path.md``) has had two
independent reviews (chips commit ``7bf0cf82``). The PROM 1.1005 ARC read
(``software/firmware/visws/boot-path.md``, "ARC firmware services, tree and
descriptors", chips commit ``3dde05c8``) has not been reviewed, and a fact that
rests only on it says so. The chips ``software/firmware/visws/prom-console-path.md`` and
the HR-EXP rows of ``software/visws/hal-requirements.md`` are not yet
re-reviewed either, and facts that rest only on them say so.

Firmware. PROM 1.1005 is the reference release for the model. Its flash
image has SHA-256
``9367dc0b496b78283acee7201405c7871f2ec24e957917f6affbbc927a1b2ec3``. PROM
1.0006, whose flash image has SHA-256
``e33af79a9111568e1e4b8f31d4810c46cd38408fa04f54426d2c34eff288d69d``,
was read first and compared with it. Where a page says "the PROM" the two
agree at the hardware interface, and a difference is named. No firmware bytes
are distributed with QEMU.

Products
========

.. list-table::
   :header-rows: 1
   :widths: 14 43 43

   * -
     - 320
     - 540
   * - Processors
     - One or two Pentium II, Slot 1, 100 MHz front-side bus
     - One to four Pentium III Xeon, Slot 2
   * - Memory
     - Two groups of six DIMMs, each group empty (group B only) or 128,
       256 or 512 MB; 128 MB to 1 GB
     - Four groups, group A always filled, in order; 128 MB to 2 GB
   * - IDE
     - Two UltraDMA/33 channels
     - One UltraDMA/33 channel
   * - PCI slots
     - Three: one 32-bit and two 64-bit
     - Six, on two buses of four and two
   * - On board
     - Two USB, two IEEE 1394, one serial, parallel, floppy, 10/100 Ethernet,
       analog audio, composite and S-Video in and out
     - The same

All rows are *established* by the guides (printed pages 24 and 25 and
appendix A of 007-3701-001, pages 28 to 31 and appendix A of 007-3882-001).
The release notes for PROM 1.0006 add 600 MHz Pentium III processors and
slot 2 processors with 2 MB of cache (*established*, the vendor text as
reposted). The
registry export shows one 320 with one processor reporting family 6, model 5,
stepping 2 at about 451 MHz (*observed*). The model provides one or two
processors on the 320 and up to four on the 540 (*approximation*, because the
guides state the counts and no source selects the model's processor type).
The processor type must have the model-specific registers, the memory type
range registers and a local APIC.

The machine types are ``visws320`` (one or two Pentium II, up to 1 GiB,
board type 0) and ``visws540`` (one to four Pentium III, up to 2 GiB, board
type 1). RAM is a multiple of 128 MiB and defaults to 128 MiB. ``-bios`` takes
the flash image. The machines have video channels that count fields, raise
interrupts and move test pixels, and IEEE 1394 registers that move no data. Audio plays through ``-audiodev``
(:ref:`sgi-visws-lithium`). The
display is the frame buffer scan-out of :ref:`sgi-visws-arsenic`. Whether the
PROM's console is it or the first serial port, ``-serial``, follows the
firmware environment, below.

Topology
========

.. code-block:: text

   1..4 processors (front-side bus)
         |
      Cobalt ---- memory (the graphics memory is part of it)
      |   \---- 3D engine, video DMA ---- Arsenic (display)
      |
   Lithium ---- bridge A (bus 1) ---- Ethernet (device 3), option slots
      |---- bridge B (bus 0) ---- PIIX4 (device 4: ISA bridge, IDE, USB,
      |                                  power management, two 8259s)
      |                             \-- NS87307 Super I/O (serial,
      |                                  parallel, floppy, GPIO, power)
      \---- audio engine ---- AD1843 codec

Lithium contains both PCI bridges and the audio engine (*software
expectation*, Linux platform notes). Bridge B is bus 0 and bridge A bus 1
(*software expectation*, PROM 1.1005). The Super I/O is on the
PIIX4's ISA side (*inferred*, because it is at the usual Super I/O ports and
no source places it elsewhere). The video channels are on :ref:`sgi-visws-video-io`. The 320 guide's text describes one PCI bus holding the PIIX4
and three slots, but its slot table labels two buses, and the kernel finds
two bridges on every machine. The wiring below comes from the HAL's tables.

Physical address map
====================

.. list-table::
   :header-rows: 1
   :widths: 24 14 38 24

   * - Physical address
     - Size
     - What
     - Rating
   * - ``0x00000000``
     - RAM size
     - RAM. The HAL writes the warm-reset vector at ``0x467`` and the
       reset flag at ``0x472`` in the first page.
     - *software expectation*
   * - ``0x00000504`` to ``0x00000506``
     - 3 bytes
     - Mailbox bytes of the processor start-up: the next local APIC
       identifier at ``0x504``, a lock at ``0x505`` and a state byte at
       ``0x506``.
     - *software expectation*, PROM 1.1005
   * - ``0x00001000``
     - one page
     - Firmware tables: system parameter block, vector tables at
       ``0x1200`` and ``0x1300``, processor table at ``0x1e00``.
       Written by the PROM.
     - *software expectation*
   * - ``0x00050000``
     - ``0x210``
     - Start-up stub the PROM copies for the other processors.
     - *software expectation*
   * - ``0x00080000``
     - 512 KiB
     - Copy of the flash the PROM makes before it expands its modules to
       ``0x1100000`` (``0xf00000`` in PROM 1.0006), with its boot stack at
       ``0xeffff0``.
     - *software expectation*
   * - ``0x000d8000``
     - ``0x2400``
     - Under KVM with one processor, unless ``tpr-patching=off``
       (:ref:`sgi-visws-tpr`), the ``kvmvapic`` option ROM image, inside the
       PROM's copy of its modules, once a Windows kernel runs. Absent
       otherwise.
     - *approximation*
   * - ``0x000f0020``
     - 32 bytes
     - ACPI root pointer the PROM writes (PROM 1.1005 only)
     - *software expectation*, PROM 1.1005
   * - ``0x000f8000``
     - 32 KiB
     - Embedded legacy BIOS image, a full 32 KiB real-mode BIOS ("Main BIOS
       v1.0 SGI", dated 01/01/99), which the PROM copies here with plain stores
       when its V86 set-up runs. Option ROMs are copied to ``0xc0100`` and up.
     - *software expectation*, PROM 1.1005, prom-console-path page, not yet
       re-reviewed; the image identity, unreviewed listing
   * - ``0xc2000000``
     - not known
     - Cobalt processor block
     - *software expectation*
   * - ``0xc4000000``
     - 4 KiB at least
     - Cobalt interrupt controller
     - *software expectation*
   * - ``0xc6000000``
     - not known
     - Cobalt memory controller
     - *software expectation*
   * - ``0xc8000000``
     - ``0x19000``
     - Rendering engine window (:ref:`sgi-visws-rendering-engine`)
     - *inferred*
   * - ``0xca000000``
     - 4 bytes
     - Display retrace register (not covered here)
     - *inferred*
   * - ``0xd0000000``
     - ``0x81000`` at least
     - Display back end (:ref:`sgi-visws-arsenic`). The PROM maps ``0x81``
       pages and no software uses an offset above ``0x780fc``. The decode
       extent is unknown.
     - *software expectation*
   * - ``0xf0000000``
     - 64 MiB
     - PCI memory of bridge A. One 320's registry export gives the range;
       the 540's is the model's choice.
     - *observed* for the 320, *approximation* for the 540
   * - ``0xf4000000``
     - 64 MiB
     - PCI memory of bridge B, with the same basis
     - *observed* for the 320, *approximation* for the 540
   * - ``0xf8000000``, ``0xf9000000``, ``0xfa000000``, ``0xfb000000``
     - ``0x80`` bytes mapped each, with a second 8-byte mapping each
     - Four video channel register files (:ref:`sgi-visws-video-io`). The
       decode extent is *unknown*.
     - *software expectation*, chips ``809466e7``
   * - ``0xfc000000``
     - 4 KiB
     - Lithium bridge A window
     - *software expectation*
   * - ``0xfd000000``
     - 4 KiB
     - Lithium bridge B window
     - *software expectation*
   * - ``0xfc800000``, ``0xfd800000``
     - 8 MiB each
     - One further window per bridge, A then B. Role not traced.
     - *software expectation*, PROM 1.1005
   * - ``0xfe000000``
     - 4 KiB
     - IEEE 1394 link window (:ref:`sgi-visws-ieee1394`). Which chip decodes
       it is *unknown*.
     - *software expectation*, chips ``7f0a1bd2``
   * - ``0xfee00000``
     - 4 KiB
     - Local APIC of each processor
     - *software expectation*
   * - ``0xff000000``
     - two pages
     - Lithium audio register block; the page at ``+0x1000`` is the audio
       engine's first page (:ref:`sgi-visws-lithium`).
     - *software expectation*
   * - ``0xff00f000``, ``0xff010000``
     - 4 KiB each
     - Lithium audio engine pages
     - *software expectation*
   * - ``0xff005000``
     - ``0x20``
     - I2C master of the analog video chips (:ref:`sgi-visws-jack`). Which
       chip decodes it is *unknown*.
     - *software expectation*, chips ``7f0a1bd2``
   * - ``0xfff80000``
     - 512 KiB
     - Flash, which holds the reset vector at ``0xfffffff0``
     - *software expectation*

The PROM also maps ``0xfe000000``, ``0xff004000``, ``0xff018000`` and
``0xff01c000``, Lithium-side blocks whose uses are mostly not described, and the
word at ``0xff01c004`` selects the Lithium generation (*software
expectation*, PROM 1.1005; :ref:`sgi-visws-lithium`). The PROM puts the legacy
BIOS image at ``0xf8000`` to ``0xfffff`` with plain stores and no chipset
shadow-control write, so the first megabyte is plain RAM (*inferred*). The
PROM's revision text prints the top nibble of the dword at ``0xfe000000``
as the 1394 figure, when its bus speed code is 100 (*software expectation*,
PROM 1.1005, unreviewed). The model maps ``0xfe000000`` as the IEEE 1394
window (:ref:`sgi-visws-ieee1394`), where that read returns 0, leaves
``0xff004000`` unassigned, so that read returns ones, and maps the others (see
"Machine wiring"). Any other physical address that
nothing claims reads as all ones and drops writes (*approximation*, logged
as unimplemented), and the model decodes no legacy VGA range, whose
existence is *unknown*.

The graphics reservation is in :ref:`sgi-visws-cobalt`.

.. _sgi-visws-ram:

RAM
---

The machine gives the Cobalt device a RAM size that is a multiple of 128 MiB
from 128 MiB to 2 GiB, at most 1 GiB on the 320 and 2 GiB on the 540
(*established*, by the guides).

- Linux assumes RAM is contiguous from 0 to the size its loader passes, less
  the graphics reservation (*software expectation*).
- The registry export of the 320 with 512 MiB shows RAM at ``0x00000000`` to
  ``0x0fffffff`` and ``0x20000000`` to ``0x2fffffff`` with nothing between
  (*observed*). With the PROM's probe spacing of 128 MiB per slot that is slots
  0 and 1 and slots 4 and 5. The guides give the 320 two memory groups and the
  540 four, each holding up to 512 MiB, which is four slots. That group n
  starts at ``n * 512 MiB`` is *inferred* from the one observation, the slot
  spacing and the group sizes.
- The model places all RAM contiguously from 0, and so cannot produce a hole
  (*approximation*). That matches the inferred hardware layout when every
  populated group below the last is a full 512 MiB. It differs for a
  configuration such as two groups of 256 MiB, the one real configuration
  observed. Which layout the PROM expects, and the layout for any other memory
  configuration, are *unknown*.
- The PROM's self-test probes slot i, for i from 0 to 15, with four 32-byte
  patterns at ``i * 128 MiB + 64 MiB`` in 16 MiB steps and a zero word at
  ``0x00fffffc``, and reads them back (*inferred*, from a listing,
  :ref:`sgi-visws-cobalt`). The model answers a write and read-back at the
  probe addresses of every slot RAM covers, and an address no RAM covers
  reads as all ones, so the probe finds that slot empty (*approximation*).
- The PROM needs plain RAM at ``0`` to ``0xf60000``, ``0x110000`` to
  ``0x11ffff``, ``0x50000`` and ``0xc0080``, present before the probe runs
  (*software expectation*, PROM 1.1005).

Machine wiring
==============

The machine contract the Cobalt and Lithium devices imply. The addresses,
sizes and wiring in each row are the machine's choice where no source says
otherwise, and are an *approximation* in that case.

.. list-table::
   :header-rows: 1
   :widths: 30 44 26

   * - What
     - Address or wiring
     - Rating
   * - Cobalt interrupt controller, processor block and memory controller
     - ``0xc4000000``, ``0xc2000000`` and ``0xc6000000``, 4 KiB each
     - *software expectation*; sizes *approximation*
   * - Cobalt inputs 0 to 29 and the local APICs
     - Inputs numbered by entry. The device sends its messages to the
       local APIC region at ``0xfee00000`` through a memory link.
     - *software expectation*
   * - Lithium bridge windows A and B
     - ``0xfc000000`` and ``0xfd000000``, 4 KiB each
     - *software expectation*
   * - PCI memory of bridges A and B
     - ``0xf0000000`` and ``0xf4000000``, 64 MiB each, PCI side
       ``0x80000000``. One 320's registry export gives them; the 540's are
       the model's choice.
     - *observed* for the 320, *approximation* for the 540
   * - PCI I/O of bridges A and B
     - Ports ``0x8000`` to ``0xffff`` for A and ``0`` to ``0x7fff`` for B
     - *inferred*
   * - PCI configuration ports
     - ``0xcf8`` and ``0xcfc``, 4 ports each, reaching bus 0 and then bus 1
     - *software expectation*
   * - Lithium generation block
     - ``0xff01c000``, 4 KiB, with the word at ``+4`` reading
       ``0x366c3dfb``
     - *software expectation*; the value *approximation*
   * - Lithium audio pages
     - ``0xff001000``, ``0xff00f000`` and ``0xff010000``, 4 KiB each, and a
       16 KiB RAM window at ``0xff018000``
     - *software expectation*
   * - Lithium bus masters
     - See RAM: the bridges reach RAM through a memory link, below 2 GiB
     - *approximation*
   * - Lithium outputs 0 to 15
     - Connected to Cobalt inputs 0 to 15
     - *software expectation*
   * - Lithium inputs 0 to 15
     - The primary IDE channel on input 4, the secondary on input 2 (320
       only) and the 8259 pair on input 12. The PIIX4 IDE function raises no
       PCI pin.
     - *software expectation*, HAL
   * - USB
     - Bridge B, device 4, function 2, pin D, which reaches entry 7
     - *software expectation*
   * - Ethernet
     - Bridge A, device 3, pin A, which reaches entry 3
     - *software expectation*

I/O ports
=========

.. list-table::
   :header-rows: 1
   :widths: 22 52 26

   * - Ports
     - What
     - Rating
   * - ``0x20``, ``0xa0``, ``0x4d0``, ``0x4d1``
     - The PIIX4's two 8259 interrupt controllers and their edge and level
       control registers
     - *software expectation*
   * - ``0x2e``, ``0x2f``
     - Super I/O index and data
     - *software expectation*
   * - ``0x3f8``, ``0x2f8``
     - Serial ports, the Super I/O's two UARTs
     - *software expectation*
   * - ``0x64``
     - Keyboard controller. The HAL writes ``0xfe`` here to pulse the reset
       line.
     - *software expectation*, HAL
   * - ``0x80``
     - Diagnostic port. The PROM writes progress codes here.
     - *software expectation*
   * - ``0xed``
     - Written by the PROM, accepted with no effect.
     - *software expectation*, PROM 1.1005
   * - ``0x92``
     - The PROM's other processors set bit 1 of it, the fast A20 gate.
     - *software expectation*, PROM 1.1005
   * - ``0xcf8``, ``0xcfc``
     - PCI type 1 configuration (:ref:`sgi-visws-lithium`)
     - *software expectation*
   * - ``0xcf9``
     - PIIX4 reset control
     - *software expectation*
   * - ``0xf80`` to ``0xfbf``
     - PIIX4 power management block, placed there by the PROM. The
       general-purpose input bytes ``0xfb0`` to ``0xfb3``, the output bytes
       ``0xfb4`` to ``0xfb7`` and the status registers at ``0xf80`` to
       ``0xf8f`` are part of it.
     - *software expectation*
   * - ``0xfc0``
     - Super I/O general-purpose I/O data: the board revision
     - *software expectation*
   * - ``0xfc8``, ``0xfc9``
     - Super I/O power management index and data
     - *software expectation*
   * - ``0x70`` to ``0x73``
     - CMOS and real-time clock, with an extended bank at ``0x72`` and
       ``0x73``
     - *software expectation*, PROM 1.1005
   * - ``0x40`` to ``0x43``
     - 8254 timer
     - *inferred*

The remaining legacy ports (parallel, floppy, IDE, DMA) are the standard PC
ones (*inferred*, because the part layouts and the drivers use the standard
assignments and nothing says otherwise). The 8254 is not used by Linux or the
HAL for the clock (*software expectation*), and whether its output reaches
the 8259 is *unknown*. The model provides it with its output on input 0 of
the master 8259 (*approximation*).

PCI topology
============

Bridge B is bus 0 and bridge A is bus 1 (*software expectation*, PROM 1.1005; :ref:`sgi-visws-lithium`). Each bridge describes five device
numbers, 0 to 4, in its interrupt tables.

**Bridge A, bus 1.** The Ethernet controller is device 3 (*software
expectation*, Linux 2.2 comment "Enet is dev 3"). The registry export shows
the network controller, an Intel 82557, on the second PCI bus with a 4 KiB
register range, a 1 MiB range and 32 I/O ports (*observed*). SGI's driver
matches PCI 8086:1229 revisions 1 and 2 (*software expectation*). The
Ethernet's INTA is Cobalt line 3.

The model is QEMU's stock ``i82557b`` with three changes. Two are described
below, the station address and the missing boot ROM. The third is that the
software interrupt bit in byte 3 of the control block reads back as 0, in both
the memory and the I/O window. Windows 2000's Intel driver (``e100bnt5.sys``) tests its interrupt by
setting that bit, and its interrupt routine ignores any interrupt while byte 3
reads nonzero (*software expectation*), so the stock model, which stores the
bit, left the card at "cannot start (Code 10)". That a real chip reads the bit
as 0 is *inferred* from the driver working on one.

The PROM takes the station address from the adapter's serial EEPROM, which
the stock model fills from the NIC's MAC address, and stores it as its
``eaddr`` setting. Its configuration check flags an address that does not
begin with SGI's company id, ``08:00:69`` (*software expectation*, PROM 1.1005
at image address ``0x11010b0``, chips ``3bed10c1d586``,
``software/visws/boot-path.md``). On the model ``52:54:00`` gets "EADDR"
listed as out of range and ``08:00:69`` does not, with nothing else changed,
and an ``eaddr=08:00:69:...`` in the flash environment with no adapter does
not help, so the PROM takes the address from the adapter. The model therefore
rewrites the address QEMU generates, ``52:54:00:12:34:xx``, to
``08:00:69:12:34:xx`` (*approximation*: the last three octets are QEMU's, not
a real board's). An address given with ``mac=`` is kept, and so is the
anomaly when it lies outside the block. Whether a real board's PROM accepts
other vendor blocks is *unknown*.

The model gives the Ethernet controller no boot ROM. QEMU's stock card carries
an iPXE image, and the PROM runs its embedded legacy BIOS when its PCI scan
finds an x86 option ROM (*software expectation*, see the V86 set-up below).
On the model, with the image present, 9 of 52 cold starts of a Windows 2000
disk on ``visws540`` spent 75 to 306 seconds in that BIOS before the PROM went
on, and 1 of 10 on ``visws320`` spent 224 seconds. With ``Vx86DoNotRunBIOS=y``
the BIOS did not run and Windows loaded in 49 to 73 seconds in all 12 starts.
Without the image none of 30 starts (20 on ``visws540``, 10 on ``visws320``)
entered the BIOS. What keeps the BIOS in its real-time-clock start-up code is
*unknown*. That a real board's controller has no x86 ROM is *inferred*, and
from another inference: a stock board without such a card does not run the
BIOS (*inferred*, below), and no published capture of a real board's option
ROMs settles it.

*Guest check.* Windows 2000 finds the card, takes a DHCP lease and passes a
4 MiB download and a 1 MiB upload against a host listener at ``10.0.2.2``
with matching CRC-32 values. NT 4.0 installs the Intel 82557 adapter and TCP/IP
from its list and does the same on the model. NT 4.0's Server
service then fails with system error 1130 with 128 and 256 MiB of RAM and
with no adapter. The cause is a mismatch in the guest: adding networking from
the original disc copies the 1996 ``srv.sys`` over the one the service pack
installed, and the pack's ``srvsvc.dll`` does not start it. Reapplying Service
Pack 4 fixes it; no registry value (``IRPStackSize``, ``Size``) did.

**Bridge B, bus 0.** The PIIX4 is device 4 (*software expectation*). Its
functions are the ISA bridge (function 0), the power management function
(function 3), the USB controller (function 2, pin D) and IDE
(function 1, *inferred* from the standard part). SGI's USB driver matches
PCI 8086:7112 (*software expectation*).

The other device numbers are the option slots, wired for interrupts as the
table in the next section shows. The guides give the 320 one half-length
32-bit slot on bus 0 and two 64-bit slots on bus 1, and the 540 a four-slot
bus and a two-slot bus (*established*). Read with the HAL's tables, the
320's slots are device 0 of bus 0 and devices 0 and 1 of bus 1, and the
540's are devices 0 to 3 of bus 0 and devices 0 and 1 of bus 1 (*inferred*).
Device 2 of bus 1 has pin A wired on the newest generation and is not a
slot on either product, and what sits there on a 540 is *unknown*. Which
physical slot number is which device is *unknown*. The model provides
empty slots at those devices for each product (*approximation*, the
inference above). A SCSI controller on the 540 is an option card, not a board
device (*inferred*, because the guides list no SCSI port). The PROM binds a
SCSI driver only to a QLogic ISP1080 (see "Boot devices"). The model has no
SCSI controller by default; :ref:`sgi-visws-qlogic-isp1080` is added with
``-device``. The DA1100 digital audio card is an option card too
(:ref:`sgi-visws-da1100`). The 540's SD1100 serial digital video board is not
a PCI card, and the model gives only its input expander's byte
(:ref:`sgi-visws-sd1100`).

IEEE 1394 is not found by the Windows driver by scanning PCI (*software
expectation*). Where the 1394 controller sits is *unknown*. The model has a
register window and PHY control word for it (:ref:`sgi-visws-ieee1394`) and
provides no host video or audio inputs and outputs: its video channels keep
registers, a field clock and a test pixel path (:ref:`sgi-visws-video-io`), and
its analog video chips answer an I2C master without a signal
(:ref:`sgi-visws-jack`).

Interrupt wiring
================

There is no I/O APIC. Linux skips I/O APIC set-up (*software expectation*),
and the HAL masks the local APIC's LINT0 input (*software expectation*, HAL).
The PROM leaves the boot processor's local APIC in one of two states
(*software expectation*, PROM 1.1005, prom-console-path page, not yet
re-reviewed):

- Without the V86 task it software-enables the APIC with its ID set to 0 and
  writes no local vector table entry, so those keep their reset values
  (*inferred* as masked).
- With the V86 task it writes, in order: task priority ``0xff``, spurious vector
  ``0x100`` and then ``0x11f`` after the logical-destination and flat-model
  writes (logical ID 1), error vector ``0xe3``, timer ``0x300fd`` (masked,
  periodic), performance counter ``0x100fe`` (masked), LINT0 ``0x1001f``
  (masked) and LINT1 ``0x184ff`` (masked, non-maskable, level), clears the error
  status and sets task priority 0. After the task returns, the main module sets
  task priority ``0xff``, software-disables the APIC, rewrites every Cobalt
  interrupt controller entry masked and level triggered and clears the
  controller's enable bit.

The other processors' start-up stub writes no local vector table entry
(*inferred*, since the hook routines were only scanned), so what those tables
hold is whatever the processor leaves at start and at INIT. The PIIX4's interrupt output does not reach a
processor directly (*inferred*). Every device interrupt passes through the 30
lines of the Cobalt interrupt controller (:ref:`sgi-visws-cobalt`) and from
there to the processors' local APICs. The PIIX4 sources reach it like this:

- The two cascaded 8259s drive Cobalt line 12 with their combined output
  (*software expectation*). The PROM initialises the 8259s with master vector
  base ``0x08`` and slave base ``0x70``, and the HAL with bases 0 and 8, always
  with every input masked. Before it hands over, the PROM also writes
  ``0x80808080`` to the PIIX4's four PCI interrupt routing registers, which
  disables each, and writes 0 and 6 to the edge and level control registers
  at ``0x4d0`` and ``0x4d1`` (*software expectation*, PROM 1.0006 and PROM
  1.1005). Software finds the interrupting input by polling: it
  writes the poll command ``0x0c`` to port ``0x20``, reads the port, follows
  input 2 into the slave, and acknowledges with a specific end of
  interrupt on the master (``0x60`` plus the input, ``0x62`` for a slave
  source) and a non-specific one on the slave (*software expectation*, HAL). The model's 8259 therefore implements poll mode, both kinds of
  end of interrupt and masking as the standard part does (*approximation*,
  because only these uses are stated).
- The two IDE channels bypass the 8259. Primary IDE (ISA IRQ 14) drives Cobalt
  line 4 and secondary (IRQ 15) line 2 on the newest board generation, and
  the 540 has only the primary (*software expectation*, HAL).
- The USB function drives line 7 through pin D of device 4 on bus 0
  (*software expectation*).
- The other legacy devices (serial, floppy, parallel) use the 8259
  (*software expectation*, Linux 2.6 and the HAL). The Super I/O steers some
  legacy inputs on other board generations (*software expectation*, HAL). The model has no steering and no other generation
  (*approximation*).
- The PIIX4's power-management interrupt is ISA IRQ 9, enabled for the power
  button (*software expectation*, HAL).

PCI interrupt pins reach lines as the HAL's table gives for the newest board
generation. Each row is a device number, and each entry lists the line for
pin A, B, C and D (*software expectation*, HAL):

.. list-table::
   :header-rows: 1
   :widths: 22 39 39

   * - Device
     - Bridge A (bus 1)
     - Bridge B (bus 0)
   * - 0
     - 0, 5, 6, 5
     - 8, 13, 14, 15
   * - 1
     - 1, 6, 5, 6
     - 9, 15, 13, 14
   * - 2
     - 2 for pin A only
     - 10, 14, 15, 13
   * - 3
     - 3 for pin A only (Ethernet)
     - 11, 13, 14, 15
   * - 4
     - none
     - pin D only, 7 (USB)

Linux 2.6's map disagrees for bridge B's shared pins. The model follows the
HAL's table (*approximation*), and the disagreement is *unknown* to be
settled. The enable bits that gate lines below 16 are in
:ref:`sgi-visws-lithium`.

Processors
==========

The firmware leaves a 16-bit processor count at physical ``0x1e00`` and, from
``0x1e02``, one 20-byte entry per processor. Linux reads at most four
entries and the HAL reads the same table. The HAL uses a built-in table when
the count is 0 (*software expectation*). There is no MP floating pointer, no
E820 map and no ACPI table that describes processors (*software expectation*).
An entry is:

.. list-table::
   :header-rows: 1
   :widths: 14 86

   * - Bytes
     - Meaning
   * - 0
     - Type, 0
   * - 1
     - Local APIC identifier
   * - 2
     - Local APIC version
   * - 3
     - Flags: bit 0 enabled, bit 1 boot processor
   * - 4 to 7
     - CPUID leaf 1, EAX
   * - 8 to 11
     - CPUID leaf 1, EDX
   * - 12 to 15
     - CPUID leaf 2, EAX
   * - 16 to 19
     - CPUID leaf 2, EDX

The layout is *software expectation* (HAL and PROM agree; Linux reads the
first twelve bytes). Linux keeps only enabled entries, takes the entry with
the boot flag as the boot processor, rejects an identifier of 15 or above
(255 and above when the version is ``0x14`` or more) and substitutes version
``0x10`` for 0. The count is also capped at four. Each processor writes its
own entry and increments the count, so the entries matter only if the
model inspects them.

The PROM writes the table and wakes the other processors itself, with no
warm-reset vector and no CMOS shutdown byte (*software expectation*, PROM
1.1005; PROM 1.0006 read the same). The boot processor:

1. stores the count 1 at ``0x1e00`` and clears the mailbox bytes at
   ``0x504`` and ``0x505``;
2. copies a ``0x210``-byte start-up stub to ``0x50000``;
3. enables its local APIC, sets its local APIC identifier to its sequence
   number, 0, writes its own entry, and sets bits 27:24 of the Cobalt
   interrupt controller identification register to 4;
4. clears the local APIC error status and sends a start-up interrupt with
   vector ``0x50`` to all other processors;
5. waits a fixed loop, ``0x180000`` iterations on a 320 and ``0xe00000`` on
   a 540, reads the error status, sends INIT assert and deassert to the same
   set, and clears the error status again, which parks the others in
   wait-for-start-up state for the operating system.

Each other processor runs the stub: it takes the byte lock at ``0x505``,
enters protected mode, sets bit 1 of port ``0x92``, takes its local APIC
identifier from the counter at ``0x504``, increments the count, writes its
entry at ``0x1e02 + 20 * (count - 1)``, clears the fixed-range MTRRs only,
releases the lock, sets the mailbox byte ``0x506`` to ``0xaa`` and halts. The
wait is a spin and not a handshake, so on the model a missing second
processor leaves the count at 1. Linux and the HAL start processors the usual way,
with the warm-reset vector at ``0x467``, CMOS shutdown byte ``0x0f`` set to
``0x0a``, INIT and, if the first entry's version is non-zero, two start-up
interrupts (*software expectation*).

The wait is a fixed count of loop iterations: about 1.5 ms of host time on
the 320 and 13 ms on the 540, measured on the model from an IPI trace. That is short beside a
second vCPU thread's first run, which translates the start-up stub and the
PROM's per-processor routines from cold, about 5 ms. With a thread per
processor, PROM 1.1005 often sends INIT first and parks the second processor
before it writes its entry, so the count reads 1, or reads 2 with an empty
entry. The configuration check then reports "CPU count changed by 1" or, for
the empty entry, "Illegal CPU jumper setting" and "Incompatible CPUs installed
in system", and the PROM stops with an exception after Esc (model runs, one
thread per processor: with two processors 4 of 8 boots of the 540 and 8 of 8
of the 320 lacked the second processor). The verdict follows the
table and not any register the model returns, since the same registers give
a clean verdict when the entry is there (*inferred*; the chips PROM notes show
the check comparing the table's per-processor words).

The check (PROM 1.1005 at ``0x11010b0``) reads no board jumper register; the
speed word comes from MSR ``0x2a`` masked with ``0x3c80000`` (bits 19 and 22
to 25) and looked up in a speed table at ``0x11197f0`` (*software
expectation*). This address and the others below, such as ``0x119c470``, are
RAM addresses of the unpacked main module loaded at ``0x1100000``, not image
offsets. For each of four slots the check takes the processor table's
signature and a speed word that the processor's own cache and clock hook
stores at index count minus 1 in a PROM array at ``0x119c470``. "Illegal CPU
jumper setting" means a slot below the count has no speed word, and
"Incompatible CPUs installed in system" means its signature differs from
slot 0's, which an empty entry does (*software expectation*, PROM 1.1005
listing and the model's RAM after the boot). Each start-up stub runs its hooks,
including that one, before it writes its entry. A processor that stops before
the hook stores its speed word gets both messages; one that stops after the
hook and before it writes its entry gets "Incompatible" alone. With
``thread=multi`` on one debug_tcg build, 5 of 5 boots of the 320 showed this:
4 with both messages, 1 with "Incompatible" alone (*observed*). Other builds
differ: 7 boots on an optimised build gave 2 clean and 5 that lost the
processor (count 1), none with either message. The hook returns at once
unless CPUID leaf 0 reads ``GenuineIntel``, and only the boot processor's
speed word has a fallback, computed when the check asks for it.

Both products therefore run TCG on one thread (``-accel tcg,thread=single``,
set from the machine's compat properties; *approximation*). On one thread an
inter-processor interrupt does not end the sender's turn, so the target runs
only after the next device interrupt or round-robin kick (100 ms by default).
The PROM's wake-up survived that by accident: the second processor took INIT
and the still-pending start-up IPI together after the spin, then ran its stub
(in a model trace). Windows did not. The HAL builds a page directory
with low memory identity-mapped, sends INIT and two start-up IPIs, waits a
bounded time for the processor to report and then frees the directory. The
second processor took its start-up IPI 7 to 15 ms after it was sent; when
that was too late, the freed directory's first entry held a pool list pointer
(``0x8047fdc0`` in Windows 2000), the processor's first fetch with paging on
faulted, and the triple fault reset the machine to the PROM (model runs: reset
in 11 of 20 boots of Windows 2000 and 10 of 20 of NT 4.0 on the 540, 8
and 10 of 20 on the 320; the wait of about 15 ms is *inferred* from the
latencies of passing and failing boots).

So the machine ends the sender's turn when it sends a start-up IPI (an
overlay on the local APIC's interrupt command register that forwards every
access to the APIC) and sets the kick period to 1 s. A woken processor then
runs its start-up before the sender resumes, as parallel processors would,
and a kick seldom cuts it short (*approximation*: host scheduling only, no
guest-visible register changes). The overlay exists only when the processor
model has a local APIC, and acts on 32-bit writes to the register's low word.
It is a TCG device: with KVM the in-kernel APIC handles ``0xfee00000``, so
the overlay is never reached. A write to the register through the x2APIC MSR
(``0x830``) does not pass through memory and bypasses it.

Other IPIs keep the round-robin turns. On the model, 24 boots (6 per system
and product, ``-smp 2``, an installed Windows 2000 RTM and the NT 4.0
colour-icon disk) all started both processors without a reset.
``KeNumberProcessors`` read 2 in the 12 Windows 2000 boots, whose QMP
screendumps show the desktop, and QMP screendumps of the 12 NT 4.0 boots show
the logon prompt. None lost the PROM's second processor.

Any kick of the one thread ends the running processor's turn: the round-robin
timer, a device interrupt, or the force-quiescent kick that the RCU thread
sends the running processor. When one lands inside the second processor's
start-up, the boot processor gets the thread and runs its whole fixed wait
before the second processor runs again, and its INIT then parks the second
processor before it has counted itself or stored its identifier. In a turn
trace of the model with no INIT hold, the RCU thread's kick ended the second
processor's turn 100 and 170 us in, and the boot processor then ran 115 and
118 ms with no turn in between. Processors that run in parallel
do not lose this way, because the stub block the PROM copies to ``0x50000``
is ``0x210`` bytes and its wait is ``0x180000`` loops on a 320 and
``0xe00000`` on a 540 (*inferred* from those sizes; the PROM's copied block
itself was not read).

So the overlay also holds an INIT back. When the write would reach a processor
that a start-up IPI has started and that has not halted, the write is undone
before it reaches the APIC and the boot processor's turn ends. The write runs
again once the other processors have had their turn, and goes through when they
have halted or after 4 such turns
(*approximation*: host scheduling only; the guest sees its store complete
later, as with a slow bus). A processor that never halts, running kernel code,
delays an INIT sent to it by up to 4 turns, and then the INIT goes anyway and
is logged as unimplemented. An INIT with a physical destination counts as sent
to that processor alone; any other INIT, a shorthand or a logical destination,
counts as sent to every processor but the sender. Single-thread TCG only: with
``-accel tcg,thread=multi`` the processors do run in parallel and the write is
never held. The ``smp-wake-cut`` qtest ends the stub's turn with a PAUSE,
``smp-wake-stuck`` has a stub that never halts, ``smp-wake-destination`` sends
the INIT to a processor that has not started, to one that has and to a logical
destination, and ``smp-wake-second-init`` sends a second INIT after one that
was held for the full 4 turns. What this does not cover is the HAL's bounded
wait: a kick inside the second processor's start-up while the HAL polls for it
is not held back (*unknown*; a Windows boot with the turn trace under host load
would settle it).

Two processors that spin on each other with no interrupt between them
switch once a second. ``-accel tcg,thread=multi`` brings the PROM failure
back. The Configuration
row still reports "CPU count changed", "CPU core frequency changed" and
"Memory configuration changed" on the first boot after a cold start, with
one processor as well as two, because the model's CMOS starts erased; the
next boot in the same run reports none of them on the model.

One thread for both processors costs guests that spin on each other.
SGI's Linux 2.6.0-test2 SMP kernel (booted through the PROM and arclx2)
hangs on the model in its MTRR rendezvous after "mtrr: corrected
configuration." on both products (4 of 4 boots of the 540 and 2 of 2 of the
320 with two processors). The master's final step clears a gate and returns, and
the other processor still spins on that gate in the master's stack frame
(read from the stopped model: its handler's data pointer lies in a frame that
later calls reuse, and the gate word there is non-zero). Run in turns, the spinning
processor's PAUSE hands the host thread to the master, which unwinds and
reuses the frame before the other processor runs again. With one thread per
processor (``-accel tcg,thread=multi``, one boot with the second
processor found) the kernel passes that point. This is a race in the
kernel that real parallel processors win (*inferred* from the kernel's
code; a shorter ``rr-kick-period-ns`` of 1 ms passed in one boot and hung in
another). Ending a turn on an IPI does not help, because clearing the gate
sends none (*inferred*; not booted with that change). The same runs show the
kernel's APIC timer calibrating at twice the true rate (3961 MHz against
1980 MHz bus, 1000 MHz with threads) and "TSC skew" of 200 to 500
microseconds, because the processors take turns (on the model; absent with
threads, so not a Cobalt or time-stamp counter fault). The choice stays an
*approximation*: threads lose the second processor in the PROM's wake-up
wait, one thread loses guests that wait for each other. Linux needs
``thread=multi`` and a boot in which the PROM found both processors.

The HAL's calibration rendezvous writes the time-stamp counter to zero on every
processor (MSR ``0x10``), so the processors' counters must agree. Whether they
agree on real hardware is *unknown* (*software expectation*, HAL, chips
hal-requirements HR-EXP rows, not yet re-reviewed).

Under TCG the model drops that write: ``helper_wrmsr`` has no case for MSR
``0x10`` and ``helper_rdmsr`` has none either, as the source of
``target/i386/tcg/system/misc_helper.c`` reads. Both HALs scale the
performance counter from the counter itself: the calibration writes 0 at the
start of two laps between clock update flags, reads the counter at the end
and stores the low 32 bits, rounded to 10 kHz, as the counter frequency, and
``KeQueryPerformanceCounter`` returns the counter (*software expectation*,
NT 4.0 HAL 1.3 image ``0926cd50``, calibration routine ``0x8002c840`` with the
write at ``0x8002c8ab``, chips ``software/visws/hal-requirements.md``
HR-CLK-06; Windows 2000 SP4 HAL image ``213b3d97``, write at
``0x8002ea0b``). With the write dropped the stored frequency is the host
counter since QEMU started, modulo 2^32, so every boot calibrates to a
different rate and a program that times with ``QueryPerformanceCounter``
reads wrong seconds. On one host with a 2.000 GHz counter, 23 boots
calibrated to rates from 19 to 4,074 MHz: 12 Windows 2000 boots from 19 to
4,074 MHz and 11 NT 4.0 boots from 369 to 2,370 MHz. The rate follows the
counter: from the time of the last calibration read in three traced boots,
the stored value is predicted to 13 ppm on NT 4.0 (two boots) and 0.15
percent on Windows 2000 (one). Six boots of a build that implements the write
calibrated to 1.9999 to 2.0000 GHz. KVM is not affected (*inferred*, not
run). Whether the processors' counters agree on real hardware stays
*unknown*, as above.

The PROM needs local APICs that accept the start-up and INIT broadcasts, RAM
at ``0x50000`` and ``0x1000`` to ``0x1fff``, and port ``0x92``. A non-zero
local APIC version in the first entry makes the HAL send start-up interrupts
as well as INIT. Without the PROM, whatever loads the guest writes the
table. The model writes nothing there. Its local APIC identifiers run from 0
for the boot processor upward, as the PROM sets them (*software
expectation*, PROM 1.1005). All
processors report one CPUID signature and the same L2 size, because the PROM
reports a mismatch (*software expectation*, PROM 1.0004 and later; never
fatal).

The firmware monitor's ``hinv -v`` prints bytes 12 to 19 of each entry as TLB
and cache lines. It turns bytes 1 to 3 of the leaf 2 EAX and all four bytes
of the EDX into text, splits the text at newlines and writes a NUL at each
split without checking that one was found (*software expectation*, PROM
1.1005 listing). QEMU's own leaf 2 is EAX ``1`` and EDX ``0x002c307d``, an
encoding of its 32 KiB first-level cache and 2 MiB second-level cache. Left
alone, a zero or unknown descriptor byte leaves a line out, the first split
returns nothing, and ``hinv -v`` ends in "Unexpected exception in ARCS mode"
right after the ``Features:`` lines (on the model, PROM 1.1005, ``visws320``
and ``visws540``; plain ``hinv`` is not affected).

Both products therefore answer leaf 2 with EAX ``0x03020101``, EBX and ECX
``0``, and EDX ``0x0c040843``. The descriptors are *established* by Intel's
application note on processor identification (AP-485, order number 241618,
revision 039): 4 KB and 4 MB instruction TLBs (``0x01``, ``0x02``), a 4 KB
data TLB (``0x03``), a 4 MB data TLB (``0x04``), a 16 KB 4-way first-level
instruction cache (``0x08``), a 16 KB 4-way first-level data cache (``0x0c``)
and a 512 KB 4-way second-level cache with 32-byte lines (``0x43``). The note
gives no raw register values for a Pentium II or III, and says a model 5
Pentium II or model 7 Pentium III without a 1 MB or 2 MB descriptor has the
512 KB cache. That the real parts return exactly these four bytes in this
order is *inferred*: no held source gives the register values of a Pentium II
or III, and a read of a part's leaf 2 would settle it. The 540's real Xeon may
carry a larger second-level cache (``0x44`` or ``0x45``): which part the 540
had is *unknown*, so it uses the same 512 KB pattern. The PROM's text for
the same bytes, "64 entry" for the instruction TLB and "4 entry" for the
4 MB one, differs from the note's 32 and 2 entries, so the printed sizes
follow the PROM's own table, as the PROM printed them on the model.

With that answer ``hinv -v`` finishes on both machines and prints the TLBs and
caches (on the model, PROM 1.1005, ``visws320`` and ``visws540``). The answer comes from
two CPU properties, ``x-cpuid2-eax`` and ``x-cpuid2-edx``, that the machine's
compatibility properties set. Their default of 0 leaves QEMU's encoding in
charge of every other machine and CPU; a non-zero ``x-cpuid2-eax`` selects the
fixed answer, so ``x-cpuid2-edx`` set alone is ignored. They are a small carry in
``target/i386/cpu.c`` and ``cpu.h``, the board's only change to the CPU model
(the posted stores of :ref:`sgi-visws-rendering-engine` rest on a separate
change to the TCG memory path, commit ``85d895a2561``). To drop
it, have the PROM's parse tolerate QEMU's answer or set the table words from
firmware, then delete the two properties and the two compatibility lines.

The 540's Pentium III reports SSE in CPUID leaf 1. Windows 2000 sets
``OSFXSR`` and ``OSXMMEXCPT`` (``CR4`` read from a Windows 2000 guest on the
model), but stock NT 4.0 SP4 never sets ``OSFXSR``, so its first SSE
instruction faults. The NT 4.0 facts, and the driver that changes this on
SP4, are in :ref:`sgi-visws-guests`. SGI's OpenGL driver takes its SSE path
from CPUID alone unless the environment variable ``__GL_FORCE_KNI`` is ``0``
(*software expectation*, ``sgcoicd.dll`` 5.2.4). On ``visws540`` stock NT 4.0
SP4 therefore ends ``gltest2.exe`` in Dr. Watson, exception ``0xc000001d`` at
a ``movss``, and the same program runs after ``set __GL_FORCE_KNI=0``, both
on the model. A real Pentium III would fault the same way (*inferred*), so
the processor type is not at fault.

The PROM's second-level cache hook reads and writes the P6 model-specific
registers ``0x17``, ``0x2a``, ``0x88`` to ``0x8b``, ``0x116``, ``0x118`` to
``0x11b`` and ``0x11e`` on processors it takes for a P6 (*software
expectation*, PROM 1.1005 listing, chips ``prom-super-io-power-l2-hinv``).
QEMU's TCG answers none of them: a read returns 0 and a write is dropped, with
no fault (*inferred* from ``helper_rdmsr`` and ``helper_wrmsr``; no probe
was run). The PROM boots to its menu on the model with them reading 0
on the model; what it then records as the cache size was not read. Under KVM
the host kernel decides what an unknown MSR does.

Running under KVM
=================

``-accel kvm`` boots both products through the real PROM into Windows NT 4.0
SP4 and Windows 2000 with one or two processors (runs on a host with an AMD
EPYC 7663). What KVM
changes, and what it costs, is in this section; everything above applies to
TCG as before.

- The machine defaults to ``kernel-irqchip=split``: the local APICs run in
  the kernel (the HAL writes the task-priority register on every interrupt
  level change) and the PIIX4's 8259 pair, the 8254 and the Cobalt interrupt
  controller stay in the model. With KVM's full in-kernel irqchip its own 8259
  pair answers ports ``0x20`` to ``0xa1`` and the model's pair, which feeds
  the Cobalt, never sees a write in a model run. ``kernel-irqchip=off`` is
  refused by KVM ("KVM does not support userspace APIC"), so the overlay on
  the interrupt command register above never runs under KVM.
- KVM leaves a second processor uninitialised until an INIT, and the PROM
  sends only start-up IPIs. The machine therefore puts every processor but
  the first through KVM's INIT after reset. Without it the PROM's table kept
  one entry in 4 of 4 boots.
- Only the 320's processors hide FXSR from the guest under KVM. A Pentium II
  has FXSR and no SSE; its guests leave the MXCSR slot of their FXSAVE images
  alone, and KVM runs FXRSTOR on the host's SSE unit, which faults on
  reserved bits that the real part ignores. Windows 2000 reset with STOP
  ``0x7F`` in 3 of about 14 two-processor boots until FXSR was hidden;
  Windows then saves with FNSAVE. The hidden bit is an
  *approximation* for KVM only. The 540's Pentium III has SSE, so its guests
  keep valid MXCSR images. Hiding FXSR there made Windows 2000 skip
  ``CR4.OSFXSR`` (``CR4`` read ``0x91``) while CPUID still said SSE, and SGI's
  OpenGL driver faulted at its first SSE instruction (Dr. Watson in
  ``gltest2.exe``). With FXSR kept, ``CR4`` reads ``0x691`` on
  both processors of a two-processor Windows 2000 SP4 guest at the desktop,
  ``OSFXSR`` and ``OSXMMEXCPT`` set (15 boots). TCG's ``0x690`` differs by
  ``VME``, bit 0, which KVM's CPUID reports and TCG's does not (a CPUID probe
  on the model). The five GL tests draw the TCG frames (0 of 76,800 pixels
  differ in each of six frames, in the inline, thread-only and GPU
  configurations the machine had then).
- The PROM's wake-up wait is a fixed loop, about 1.5 ms of host time on the
  320 (above). With KVM the second processor is a host thread that the kernel
  wakes on the start-up IPI, so a loaded host can run it too late: on a host
  with a load average of about 250 on 224 CPUs, 6 of 14 two-processor PROM
  boots of the 320 lost the processor or stopped with "Unexpected exception in
  ARCS mode", against 0 of 14 on the 540 (about 13 ms) and 0 of 14 on the 320
  with TCG. The access log of a passing boot shows the second processor's
  first port access 0.21 ms after the boot processor's last logged access, and
  a failing one 2.3 ms after (``-machine io-trace``).
  The cause is host scheduling (*inferred*). No model hook can wait for the
  woken processor, because the in-kernel local APIC takes the write; a reset
  or a quieter host starts again.
- QEMU gives a named CPU model the host's CPUID vendor under KVM, so on an
  AMD host both processors read ``AuthenticAMD``. The PROM's hook leaves at
  once (a debugger sees both vCPUs read ``Auth`` in ``ebx`` at the vendor
  compare and jump to its exit), and the application processor's speed word
  stays unset. Every KVM two-processor boot on an AMD host that finds the
  processor and lets it write its entry prints "Illegal CPU jumper setting"
  (*observed*). Of 29 boots of the 320, 18 did so alone, 8 lost the processor
  and 3 got the empty entry (both messages); of 27 boots of the 540, 26 did so
  alone and 1 got the empty entry. The empty-entry boots are the timing case
  described above, INIT parking the processor before its entry, and the
  Illegal-alone boots are not a race.
- ``-cpu pentium2,vendor=GenuineIntel`` alone does not help: the hook then
  writes MSR ``0x116``, the first of its second-level cache controller MSRs.
  Register dumps of two boots show the boot processor halted at ``EIP``
  ``0xff011`` with ``ECX`` ``0x116``, and four gdb runs reach the write at
  ``0x1104349``; the PROM prints nothing more (*observed*, on an AMD host with
  ``kvm.ignore_msrs=N``). That KVM refuses the write with a fault, which the
  PROM's handler then halts on, is *inferred*; the KVM source was not read,
  and the result depends on that host setting. On an Intel host the vendor
  reads ``GenuineIntel``, so the hook takes the Intel path and writes MSR
  ``0x116``, which by the same finding may halt the PROM under KVM (*unknown*;
  no Intel host was available).
- An uncommitted experiment patch answered those MSRs in user space during
  ``-cpu ...,vendor=GenuineIntel`` runs. The configuration check was then
  clean in 16 of 16 boots of the 320, and 8 of 16 later stopped with
  "Unexpected exception in ARCS mode", for a cause not determined; one boot of
  the AMD baseline did too (*observed*). The MSR-filter lever was not pursued,
  and the ARCS exception is uninvestigated. The model keeps the host vendor.

- The engine's three buffer windows (ids 2, 5 and 6) are memory-mapped I/O.
  Every CPU store to them is a VM exit. With one vCPU and no trace file the
  pool window is RAM and costs none. The machine asks KVM to queue those stores
  (*approximation*). The queue is flushed, in
  order, before any access to the register file or the pool-flush window,
  before a read of a window, before the engine's poll timer runs, before
  Arsenic samples the buffers (refresh, screen dump, GPU lend), and when the
  machine stops or the engine resets. A store is therefore in place for the
  engine's registers, its windows and the screen by the next of those points,
  and in order against them. A read of the same bytes as plain RAM, by the
  CPU or by another device, can run ahead of it: a guest that stores through
  a window and then reads the pool as RAM, with no such access between, can
  read the old bytes for as long as it makes none (a probe read 0 for at least
  300 ms in 5 of 6 runs). No guest was seen to do that: SGI's
  OpenGL driver draws through the windows, and the five GL tests draw the TCG
  frames.
- Cobalt's timer acknowledge is a write that the machine also asks KVM to
  queue (*approximation*). The model applies it ahead of the next access to
  the processor block, ahead of the timer's next expiry and before the memory
  map changes, so a period owed at the write is replayed then. A read of the
  status register applies it first. The rule is on :ref:`sgi-visws-cobalt`.

.. _sgi-visws-tpr:

Task-priority patching
----------------------

``tpr-patching`` is on by default on ``visws320`` and ``visws540``. It acts
only when the machine runs under KVM with one processor and a local APIC.
Under TCG or with more than one processor the machine starts as usual and
the option does nothing, with no message. A ``kvmvapic.bin`` that is missing
or is not a vapic option ROM still prints a warning and turns the patcher
off. ``-machine visws320,tpr-patching=off`` turns it off, so that no guest's
memory is rewritten; that is for debugging. Under KVM every task-priority
register access of a Windows kernel is a VM exit (about 1.5 µs each). The
option puts QEMU's ``kvmvapic`` patcher to work on them, without a change to
that device: the PROM runs no option ROMs, so the machine does what the
ROM's start-up does itself.

- Once an access to the engine's register file comes from a running Windows
  kernel (paging on, a processor control block behind ``FS``, and the
  addresses ``0x800d8000`` to ``0x800da3ff`` mapping physical ``0xd8000`` to
  ``0xda3ff``), the machine copies ``kvmvapic.bin`` there and makes the
  16-bit write to port ``0x7e`` that the ROM would make. ``kvmvapic`` then
  takes over: it reports each task-priority access and rewrites the
  instruction to call a handler in that image, which keeps the value in a
  page KVM reads on every exit. Both HALs name the register by absolute
  address and use forms ``kvmvapic`` patches: 41 sites in a Windows 2000 SP4
  guest and 32 in Windows NT 4.0 SP4 (*observed*, a prototype of this
  mechanism).
- The rewrite of about 40 instructions of the running HAL in guest memory,
  and the 9 KiB kept at ``0xd8000`` to ``0xda3ff``, are an *approximation*.
  The guest sees code and data that the real board never had. Nothing on
  disk changes. The range lies in the PROM's copy at ``0x80000`` to
  ``0xfffff``, which is plain RAM in this model. Windows 2000 maps
  ``0x800a0000`` to ``0x800fffff`` onto physical ``0xa0000`` to ``0xfffff``
  page by page and never touched those pages in the runs; NT 4.0 maps them
  with one 4 MiB page, so only that the bytes stayed unchanged through a
  Doom run is observable, which is a write-side observation (*observed*,
  one run of each). Whether the PROM is re-entered at run time and reads
  that range is *unknown*.
- Effect (*observed*, the machine at its final build, three paired runs per
  guest, host load 170 to 390): KVM exits a frame in GL Doom fell from 44 to
  50 thousand to 5.6 to 5.8 thousand (Windows 2000) and from 30 to 35
  thousand to 5.9 to 6.6 thousand (NT 4.0); the frame rate rose 52 to 87 %
  (Windows 2000) and 28 to 70 % (NT 4.0), against a same-binary noise of
  about 12 %. In Quake II a frame's exits fell from 7.2 thousand to 0.7 to 0.9
  thousand (NT 4.0) and from 10.1 thousand to 0.8 to 1.0 thousand
  (Windows 2000).
- A reset clears the ROM's signature if it is there, so a rebooted guest is
  patched again (*observed*: a reset inside a Windows 2000 and an NT 4.0 run
  and the second boot reached the patched state). A snapshot saved from a
  patched run and loaded twice on each of NT 4.0 and Windows 2000 kept its
  ROM, was not patched twice and ran Doom on (*observed*, one save and two
  loads per guest). A snapshot saved with ``tpr-patching=off`` and loaded
  into a machine with the default, and the reverse, one snapshot per direction
  per guest on NT 4.0 and Windows 2000 during Doom, all kept running
  (*observed*, 4 snapshots): after the load the guest is patched with no
  visible sign in the first direction, and nothing changes in the other.
  A snapshot taken by a binary from before the patcher existed is *unknown*,
  as is whether the patcher would work with a second processor or under TCG,
  where the machine does not apply it, and with Windows releases other than
  NT 4.0 SP4 and Windows 2000 SP4.
- With the option active and a guest that is no Windows kernel, the machine
  looks at the guest on every 64th engine register write, a state
  synchronisation and a few reads each, and stops after 4096 looks, so a
  guest that never runs a Windows kernel pays that once and then nothing.
  A Windows guest that reaches its first kernel-mode engine write only
  after more than 262144 earlier writes would not be patched; the runs
  here installed long before (*inferred*, the install point was not
  traced).

Guest limitations
=================

- NT 4.0 Setup under KVM at the default 128 MiB stops at video initialisation
  with ``0xc000000d`` (*observed*). KVM gives the guest the host's CPU vendor,
  ``AuthenticAMD`` on the AMD host used (*observed*). NT 4.0's kernel enables
  write-combining only for an Intel vendor (*software expectation*, from the
  shipped kernel), and its memory-type state was all zero under KVM
  (*observed*). The display driver's request for the 16 MB frame-buffer window
  then fails for lack of system page-table entries, with 4070 free and 4096
  needed at the failing call (*observed*). Why the driver asks twice is a
  *software expectation*, from the shipped driver.
- Under TCG the same guest reads ``GenuineIntel`` and Setup reaches the
  partition screen (*observed*). Under KVM on a copy of the build with its
  vendor strings changed to ``AuthenticAMD``, 256, 384, 512 and 1024 MiB also
  reached the partition screen (*observed*, one run each, not continued past
  it). On the unpatched build (source revision not recorded) under KVM at
  256 MiB, with the same ``AuthenticAMD`` vendor, NT 4.0 Setup ran to the end: both Setup stages,
  the logon dialog and the desktop, and a clean shutdown, with no video
  error (*observed*, one run, 24 minutes to the desktop at host load 242 to
  426). The page-table count at 256 MiB was not measured, so that extra
  RAM is enough is *inferred*. Repeatability and a restart of the installed
  system were not tried.
  With ``GenuineIntel`` under KVM on this host the PROM stopped at its
  first write to a model-specific register that KVM rejects (*observed*).
  The behaviour on an Intel host is *unknown*.
- Windows 2000 Server Setup completed under KVM on ``visws540`` twice from a
  PROM started with ``-bios`` (*observed*, RAM size not recorded). Windows
  2000 Professional reached the Product Key page, where it needs a key
  (*observed*).
- On NT 4.0 under TCG on ``visws320`` the first Ctrl+Alt+Del at the logon
  dialog was ignored once and a second chord worked (*observed*, one recorded
  instance). The guest's USB keyboard driver keeps one report in a buffer
  that its interrupt and deferred routines share (*software expectation*,
  from the shipped driver), so a deferred routine that runs late loses the
  report that completes the chord. A host that stalls the guest's processor
  is the likely trigger (*inferred*). Code reading found no defect in the
  USB, HID, Lithium or Cobalt models for this event (not tested).

Board identification
====================

Board type is ``(inb(0xfb2) >> 2) & 0xf`` in the PROM, with 0 for the 320 and
1 for the 540, and 2 and 3 for two further board names PROM 1.1005 knows
(*software expectation*, PROM 1.1005). The four bits are the
PIIX4's general-purpose inputs 18 to 21, bits 2 to 5 of the byte (*software
expectation*). A different value changes the board name and the wake-up wait.
Linux reads the same byte but masks it with the port number ``0xfb2`` instead
of ``0xf``, so only bits 1, 4, 5 and 7 take part and it can never report a
540 (*inferred*, from reading the expression). The model returns 0 at
``0xfb2`` for the 320, which both the PROM and Linux read as type 0, and
``0x04`` for the 540, which the PROM reads as type 1, and 0 in every other
bit (*approximation*; the 540's byte is *unknown*).

Board revision is the low seven bits of the byte at port ``0xfc0``, the
Super I/O's GPIO data (*software expectation*). Linux maps a 320 value below
6 to revision 4, below 12 to revision 5 and otherwise 6, and a 540 to revision
2. The PROM reads the byte from that port and publishes it as BOARD REV in
the REV INFO node of the firmware's configuration tree, and the HAL reads the
node, not the port (*software expectation*, HAL and PROM 1.1005, unreviewed
ARC read). The registry export reports a board revision of
``0x11`` on one 320 (*observed*). The model returns ``0x11`` at ``0xfc0``
(*approximation*), which is the newest wiring generation. In a run of PROM
1.1005 and the HAL on the model, a PIIX4 SMBus window overlapping ``0xfc0``
made the PROM read revision 0 and publish it, and the HAL then chose the oldest
interrupt generation, which wires the primary IDE channel to Cobalt entry 1
instead of 4 (the chips repository does not record this). The same run showed
the PROM programming the SMBus base, function 3 register ``0x90``, to
``0xfd0``, which the PROM listing agrees with (*software expectation*, PROM
1.1005, :doc:`piix4`). The model keeps
SMBBA bits 15:4, so the
window sits at ``0xfd0`` and does not reach ``0xfc0``, as the datasheet gives
(*established*, datasheet). The 540's
revision byte is *unknown*. The model returns ``0x11`` for the 540 as well
(*approximation*), so it never presents the 540 revision 0 that the HAL
treats as the oldest generation.

Bit 7 of the byte at port ``0xfb1`` (the PIIX4's general-purpose input 15) is
read by the boot block as a request for floppy recovery and by the main
module as a password-override jumper (*software expectation*, PROM 1.1005). The model reads 0 there. Port ``0xfb7`` bit 4 (general-purpose
output 28) is a front-panel line the PROM only writes and reads back for
read-modify-write, and ``0xfb5`` is a latch the HAL writes
(*software expectation*). The model makes both plain read and write latches
(*approximation*). What the front-panel line drives is *unknown*.

PROM and Linux both expect the PIIX4 power management block to be enabled at
``0xf80`` and the Super I/O to answer at ``0x2e`` and ``0x2f`` before the
byte is read (*software expectation*).

Super I/O
=========

The NS87307 answers an index at port ``0x2e`` and data at ``0x2f`` (*software
expectation*). Logical devices 3 floppy, 4 parallel, 5 the second UART, 6 the
first UART, 7 GPIO and 8 power management (*software expectation*, Linux
and the HAL; the numbering of the others *inferred* from the part's standard
layout).

- Linux selects logical device 7 by writing 7 to index ``0x07``, writes the
  base ``0x0fc0`` to registers ``0x60`` and ``0x61`` (high then low byte)
  and enables the device with register ``0x30`` set to 1. It does the same
  for device 8 with base ``0x0fc8``. It then writes register 1 of the power
  management block, through index ``0xfc8`` and data ``0xfc9``, with bit 7
  set, "which enables access to the GPIO registers" (*software
  expectation*).
- The PROM does the same with 26 index and data writes that activate
  devices 0 to 8 (*software expectation*, PROM).
- The HAL does not program the GPIO and power-management bases: it reads them
  back from logical devices 7 and 8, registers ``0x60`` and ``0x61``, where
  firmware set them (*software expectation*, HAL, chips hal-requirements HR-PCI
  row, not yet re-reviewed).
- The HAL writes only the interrupt type register ``0x71`` of a logical
  device (bit 0 level, bit 1 polarity), to steer IRQs 1, 3, 4, 6, 7 and 12,
  and only from the no-8259 route table and the 540 revision 0 table, never
  on a default board (*software expectation*, HAL). The interrupt destination
  register ``0x70`` is written only by Linux 2.2, on a 320 revision 5 board
  (*software expectation*).

The two UARTs are 16550-compatible, at ``0x3f8`` with IRQ 4 and at ``0x2f8``
with IRQ 3, as logical devices 6 and 5, and the PIIX4 has no UART (*software
expectation*, PROM 1.1005). The PROM uses them as follows (*software
expectation*, PROM 1.1005):

- The self-test writes its progress text to ``0x3f8`` first, at 9600 baud,
  8N1, with interrupts off, polling bit 5 of the line status register before
  each byte. It does not test that a UART is present, so an absent UART that
  reads ``0xff`` is tolerated.
- It then writes the modem control register with 0, 1 and 2 and reads the
  modem status register with the loop-back plug test. With a plug the
  self-test's serial manager runs, and without one it continues. Extended
  CMOS byte ``0x80`` holding ``0xee`` makes a failed plug test count as a
  pass.
- After a failed self-test it loops on the console until a byte arrives on
  ``0x3f8``. An absent UART reads as data ready with ``0xff``, which the loop
  accepts, so it does not stop hard.
- Console selection (*software expectation*, PROM 1.1005, unreviewed listing). The main
  module reads the ``console`` setting and stores ``g`` when it is unset. A
  first character of exactly lowercase ``d`` makes the first serial port,
  ``0x3f8`` on interrupt 4, both console output and input. Every other value,
  including ``D``, ``G``, ``r`` and unset, selects the display and keyboard.
  The second port, ``0x2f8`` on interrupt 3, is returned only for a setting
  that begins with ``r`` on the routine that the ``d`` path and the failure
  retry reach, so no ordinary setting selects it. The V86 set-up below skips
  on ``d`` and ``D``, so ``D`` gives a display console and no BIOS.
- The display start-up runs the full display set-up only for ``g`` or ``G``
  and otherwise freezes the display (:ref:`sgi-visws-arsenic`). The two
  routines are separate, so ``D`` or an unset value selects the display with
  a frozen display. An erased or invalid environment sector loads a built-in
  table in which ``console`` is ``g``, ``rbaud`` and ``dbaud`` are ``9600``,
  ``AutoLoad`` is ``Yes`` and ``CountDown`` is ``5``; a valid sector keeps
  its own values. A fresh flash therefore gives a display console, and a
  serial console needs ``console=d`` in the environment.
- The serial driver (*software expectation*, PROM 1.1005, unreviewed listing) treats
  ``0x3f8`` and ``0x2f8`` as 16550 parts. It writes line control ``0x80``,
  scratch ``0x18``, the divisor (12 for 9600 baud) low then high, line control
  3 for 8 data bits, no parity and 1 stop bit, interrupt enable 0, modem
  control 3 and FIFO control 7. It transmits by polling line status bit 5 and
  uses no interrupts. The speed is always 9600: changing ``dbaud`` or
  ``rbaud`` only resets it to 9600 and initialises again. A break (line status
  bit 4) steps the speed through 110 to 115200 and initialises again; that this
  is a speed hunt for a terminal is *inferred*. The monitor's banner, the
  "Press Esc key to stop system boot" countdown, the command monitor and the
  menus print through the console, and the screen escape strings only when it
  is the display.
- If opening the console fails twice, the PROM prints ``*** console = %s
  ***``. Unless the setting already begins with ``d`` it then sets
  ``NoAutoLoad``, prints "CONSOLE OPEN FAILED." and selects ``d``, the serial
  port. If that fails too it prints "Cannot open any console!"
  (*software expectation*, PROM 1.1005, unreviewed listing).

The model provides an index and data pair that selects 9 logical devices,
stores and reads back the base and activate registers for the GPIO and
power management devices, applies the GPIO enable of bit 7 of power management
register 1, and returns the board revision at ``0xfc0`` (*approximation*).
It provides two 16550 UARTs at the addresses above, activated by logical
devices 5 and 6, with a loop-back that answers the PROM's test as a plain
16550 does. The baud divisor is stored and does not pace the serial line
(*approximation*). It provides the standard PC floppy and parallel port at
their usual addresses and interrupts (*approximation*). Its status register A
at the floppy base follows the controller's interrupt, which the generic
controller does not decode (*approximation*; the Super I/O page has the
detail). The first serial port is a console that works without the display,
whatever selects it. The model does not implement the interrupt steering. The part's reset values, its register map beyond what is
listed, and which of its blocks are on the board are *unknown*.

PIIX4
=====

The PIIX4 is the standard Intel part with SGI's interrupt wiring (*software
expectation*). The wiring is above. The PROM programs its ISA bridge function
(bus 0, device 4, function 0) through bridge B's configuration window with
nine writes (*software expectation*, PROM): register ``0x04`` = ``0x0f``,
``0x4e`` = ``0xf4``, ``0x60`` = ``0x09``, ``0x69`` = ``0xf2``, ``0x76`` =
``0x0c``, ``0x77`` = ``0x0c``, ``0xb0`` = ``0x4d``, ``0xb3`` = ``0x60`` and
``0xcb`` = ``0x25``. The self-test also writes register ``0x04`` with 9 and
the dword ``0x25000000`` to register ``0xc8`` through the window's data
register (*software expectation*, PROM 1.1005).
It then sets the power management function (function 3) base to ``0xf80``
at register ``0x40`` and enables it with register ``0x80`` set to 1. The
model's PIIX4 holds all of these, and accepts the base and enable writes as
the standard part does and moves the power management block to ``0xf80``
(*approximation*, because the effect of the other writes is not described by
any source). A wrong base leaves ports ``0xf80`` to ``0xfbf`` reading all
ones (*software expectation*, PROM 1.1005).

Power management registers, at the base ``0xf80``, are the status word at
``+0x00`` (bit 8 is the power button), the enable word at ``+0x02`` and the
control word at ``+0x04`` (bit 13, ``0x2000``, is the suspend enable)
(*software expectation*). Status clears on a write of one, and the PROM also
reads ``0xf8c`` and the general-purpose registers ``0xfb0`` to ``0xfb7``.
Wake status bits that read set make the self-test take its resume path, so
the model's status reads 0 after reset (*software expectation*, PROM 1.1005; the model's value an *approximation*). Linux powers off by
writing the status back to clear the power button, writing ``0x2000`` to the
control, waiting 10 ms and, in kernels up to 2.6.20, issuing a PCI special
cycle through ``0xcf8`` for device 31 function 7 and writing ``0x00120002`` to
``0xcfc`` (the stop grant cycle). Linux comments that the PIIX4 insists on it
before it powers down (*software expectation*). The HAL's power-off path writes ``0x2000`` to ``0xf84`` and sends no
stop-grant cycle (only its NMI handler does), and it does not clear the status
register (*software expectation*, HAL, chips hal-requirements HR-PWR row, not
yet re-reviewed). The HAL arms the power button
with ``0x100`` in the enable word (*software expectation*, HAL). The
general-purpose input byte at ``0xfb2`` is at ``+0x32``.

A press has no dialog and no shutdown request. The HAL's handler for ISA
IRQ 9 runs in two stages: the first, behind the 8259's line on Cobalt, polls
the 8259, ends the interrupt and sends the processor an interrupt to itself
with vector ``0xb8``; the second reads the status word, writes bit 8 back to
clear it, writes CMOS byte ``0x61`` = ``0x5a`` and ``0x2000`` to ``0xf84``,
which powers the machine off at once (*software expectation*, NT 4.0 SGI HAL
``halborg.dll`` read in guest memory; the Windows 2000 HAL file was not
matched byte for byte). QEMU reports ``SHUTDOWN`` with ``guest-shutdown``
within 50 milliseconds of ``system_powerdown`` (NT 4.0 on ``visws320`` and
``visws540``, Windows 2000 SP4 on both, at the desktop, one run each, host
load 120 to 430). The model must not repeat the line's
message ahead of the second stage's vector: see the sequence in
:ref:`sgi-visws-cobalt`. The build 2223 pre-release Windows XP HAL does the
same on IRQ 9 and also registers a power-state handler with
``ZwPowerInformation(6, ...)`` (*software expectation*, chips ``88df3b2a``,
``software/visws/hal-builds/xp-2223.md``, for that build alone). The Windows
2000 SP4 HAL registers one too (*software expectation*, same record).

The model powers the machine off on the write of ``0x2000`` to the control
word, whether or not the special cycle follows (*approximation*; enough
for both kernels). Whether a real PIIX4 needs the special cycle is
*unknown*. The power button raises ISA IRQ 9 when the enable bit is set
(*approximation*).

NT 4.0 reaches the HAL's power-off path only when the Winlogon value
``PowerdownAfterShutdown`` under ``HKLM\SOFTWARE\Microsoft\Windows
NT\CurrentVersion`` is ``1``. The installed system has ``0``, and Start >
Shut Down then stops at "It is now safe to turn off your computer" with no
write to the CMOS, ``0xfb5`` or ``0xf84`` (a trace of every region write, 150 s
after the button). With ``1`` the same guest writes CMOS byte ``0x61`` =
``0x5a``, ``0xfb5`` = ``0xbf`` and ``0xf84`` = ``0x2000`` and QEMU exits
within about ten seconds (``visws320`` with one processor, NT 4.0 on SGI's
HAL). The ``0xfb5`` write is the HAL's
read-modify-write of bit 0, which it does below board revision ``0x20``; the
model's revision ``0x11`` takes that branch and the latch reset value
``0xbf`` already has the bit set (*software expectation*, HAL).

The PIIX4's integrated 8254 timer, DMA controllers and DMA register ports,
which the PROM initialises with writes to ports ``0x08``, ``0x0b``, ``0xd0``,
``0xd2``, ``0xd4`` and ``0xd6``, are the standard parts (*inferred*).

CMOS and real-time clock
========================

The PROM uses two RAMs behind ports ``0x70`` and ``0x71``, chosen by bit 0 of
PIIX4 ISA register ``0xcb``, and an extended bank at ``0x72`` and ``0x73``.
With the bit set the PIIX4's 128 standard bytes answer, and with it clear
the Super I/O's RAM does. Its ``dumpcmos`` command prints "PiiX4 256 byte
CMOS", and with the argument ``-3`` also "307 64 byte CMOS" (*software
expectation*, PROM 1.1005). The self-test uses the second RAM before it
touches the Super I/O's configuration registers, so that RAM answers from
reset (:ref:`sgi-visws-pc87307`). In the
Super I/O's RAM it keeps a sixteen-byte fixed tag, rewritten when it differs,
and a one-shot marker in bytes ``0x2e`` and ``0x2f``: when neither holds
``0xa5`` the PROM writes ``0xa5`` to both and sets bit 0 of Cobalt processor
block ``+0x18``, and it then always zeroes both bytes. It clears bit 0 of
``0xcb`` for those accesses and sets it again. In the PIIX4's RAM it stores the
memory bank codes in sixteen standard bytes and keeps test state and a
checksummed record in the extended bank. Invalid contents are reinitialised
and nothing halts. The model provides the PIIX4's 256 bytes in two banks and
the Super I/O's 128 (:ref:`sgi-visws-pc87307`), erased at start, that keep
their contents while the machine runs (*approximation*). That the PIIX4 holds
the time of day is *inferred* from the extended bank, which is a PIIX4
feature, and from the PROM and the HAL reading the time through it. The
NS87307 also has a clock, and whether the board's runs, which would show
in its bytes ``0`` to ``0xd``, is *unknown*.

The HAL reads the clock in BCD, takes a year below 70 as 20xx and resets an
out-of-range date to 1 January 1998 (*software expectation*, HAL). It uses the update-in-progress flag (register ``0x0a``, bit 7)
as a one-second reference, which calibrates both the Cobalt timer and the
local APIC timer, so the flag must toggle about once a second. The PROM flags
a clock that is not running and falls back to the same flag for its speed
measurement, and nothing halts on a clock value (*software expectation*,
PROM 1.1005). CMOS register ``0x0f`` is the shutdown byte, set to
``0x0a`` for the other-processor start of Linux and the HAL (*software
expectation*). The model provides an MC146818-compatible clock at ``0x70``
and ``0x71`` with the update flag (*approximation*).

.. _sgi-visws-reset:

Reset
=====

At reset the processor fetches ``0xfffffff0``, where the flash holds a near
jump to offset ``0xc000`` of the segment at ``0xffff0000``: flash offset
``0x7c000``, physical ``0xffffc000`` (*software expectation*, PROM 1.1005; PROM 1.0006 read the same). The flash must read back at
``0xfff80000`` to ``0xffffffff``, with the last 64 KiB also at
``0xffff0000``, before RAM works. The PROM never looks for the image at
``0xe0000`` or ``0xf0000``. Which chip select decodes the flash at reset is
*unknown*; the boot block writes PIIX4 ISA register ``0x4e`` only after code
is already running from the flash, so the reset decode is the hardware
default (*inferred*). The model maps the top 64 KiB at reset and the rest of
the 512 KiB as the PIIX4's BIOS decode lines turn on, which the firmware's
write of ``0xf4`` to ``0x4e`` does (*inferred*, :ref:`sgi-visws-piix4`). It
accepts writes to the flash whatever the PIIX4's write-enable bit says
(*approximation*).

A write to port ``0xcf9`` restarts the machine: Linux writes ``6``, which the
PIIX4 reset control takes as processor and system reset (*software
expectation*). The HAL does the same except on the earliest boards (the 320
with a raw board revision below 12, and the 540 revision 0), where it sets
bit 0 of the Cobalt processor block register at ``+0x18`` instead
(*software expectation*, HAL). The PROM's restart and reboot also write 6 to
``0xcf9``, except on the 320 below revision 12 and the 540 below revision 2,
where they set that Cobalt bit, so the 540 revision 1 differs between the PROM
and the HAL (*software expectation*, PROM 1.1005, unreviewed ARC read). The HAL's restart path also
clears the shutdown byte, writes ``0x1234`` to ``0x472`` and pulses the
keyboard controller reset line with ``0xfe`` at port ``0x64``. The model
resets the whole machine on a write to ``0xcf9`` with bit 2 set and on
``0xfe`` at port ``0x64`` (*approximation*, because only the value 6 and the
HAL's single write are stated). It does not reset on Cobalt ``+0x18`` bit 0
(:ref:`sgi-visws-cobalt`). It returns every device to its reset values,
which are *unknown* (see the chip pages), and the processors to their reset
state at ``0xfffffff0``.

The kernel's call into the HAL to halt, power off or restart,
``HalReturnToFirmware``, takes an action from 0 to 3. In NT 4.0's HAL action 0
executes one ``hlt`` and returns, so NT 4.0 stops, action 1 powers off and
actions 2 and 3 restart. In the Windows 2000 SP4 HAL and the HAL of the
pre-release Windows XP build 2223, action 0 no longer halts: actions 0, 2 and 3
take one path (display ownership, a helper that probably commits the
firmware variables, and a reboot helper), and only action 1 powers off (*software expectation*, chips ``88df3b2a``, ``HR-PWR-05`` and
``software/visws/hal-builds/xp-2223.md``; for XP this is the pre-release build
2223 alone, not shipped XP). Only NT 4.0 halts, then, and the other two HALs
restart the machine on action 0. That the reboot helper writes 6 to ``0xcf9``
as NT 4.0's reboot routine does is *inferred*: the record reads the helper's
address and not its port writes. The model needs no state for any action: a
halt is the processor's own ``hlt`` and a restart is the reset above.

Flash
=====

The flash is 512 KiB at ``0xfff80000``, the top of the 4 GiB space, and the
reset vector at ``0xfffffff0`` is in its last bytes (*software expectation*,
HAL and PROM, whose reset code uses the same window). The HAL's table names
an M29F400T, a 4-Mbit, 16-bit, top-boot part, and its datasheet is not held
(*inferred* by the name). The firmware carries its own table of eleven
sectors (*software expectation*). With the image layout that gives seven
64 KiB sectors, then 32, 8, 8 and 16 KiB. The model fixes those sizes
(*approximation*). The PROM
1.1005 image places (*software expectation*, PROM 1.1005):

.. list-table::
   :header-rows: 1
   :widths: 30 70

   * - Flash offset
     - Contents
   * - ``0x00000`` to ``0x61f6f``
     - Module table and compressed firmware modules
   * - ``0x74000`` to ``0x79fbf``
     - Self-test module, with its 24-byte record at ``0x79fa8`` to ``0x79fbf``
   * - ``0x79fe8``
     - Record for the whole image, covering ``0x00000`` to ``0x79fff``
   * - ``0x7a000`` to ``0x7bfff``
     - ARC environment sector, 8 KiB
   * - ``0x7c000`` to ``0x7ffff``
     - Boot block, with the reset vector at ``0x7fff0``

PROM 1.0006 has a longer
module area, ``0x00000`` to ``0x6aa0f``, and the same boot block, record
position and environment sector). The environment sector holds
NUL-terminated ``NAME=value`` strings in its first ``0x1fe8`` bytes, ended
by an empty string, with a 24-byte trailer whose checksum makes the 32-bit
words of the sector sum to zero. The PROM treats the block as valid only if
its first byte is neither ``0x00`` nor ``0xff`` and the sum is zero, and
otherwise loads built-in defaults (*software expectation*, PROM; the defaults
path *inferred* from a short reading). The operating system rewrites the
sector.

The flash command set is AMD's, with 16-bit writes (*software expectation*,
PROM 1.1005 and HAL):

.. list-table::
   :header-rows: 1
   :widths: 24 76

   * - Operation
     - Sequence
   * - Unlock
     - ``0xaa`` to word ``0x5555`` and ``0x55`` to word ``0x2aaa``, byte
       offsets ``0xaaaa`` and ``0x5554``
   * - Autoselect
     - Unlock, then ``0x90`` to word ``0x5555``. Word 0 reads ``0x20`` and
       word 1 reads ``0xd5``. ``0xf0`` returns the array to read mode.
   * - Program
     - Unlock, then ``0xa0``, then the data word
   * - Sector erase
     - Unlock, ``0x80``, unlock again, then ``0x30`` at the sector address
   * - Completion
     - Poll data polling (bit 7), time-out (bit 5) and the toggle bits (6
       and 2). The HAL allows up to 30,000 polls for a program.

The PROM 1.1005 environment writer (flash image ``0x7a000``, expanded main
module routines at ``0x01112d31`` for the erase, ``0x01112c7b`` for the
status poll and ``0x0111216b`` for the writer) erases the sector in this
order (*software expectation*, PROM 1.1005):

1. After each ``0x30`` it reads the sector once. DQ3 (bit 3) clear means the
   time-out window is open and another sector may be added. DQ3 set means the
   window has already closed: the PROM counts a failed attempt, runs the
   status reads of step 3, writes ``0xf0`` and starts the erase again.
2. With all sectors issued it reads DQ3 up to 3000 times for it to set. If it
   never sets, the PROM writes ``0xf0`` and gives up.
3. It then reads the status word twice and goes on only if the two differ,
   which is DQ6 and DQ2 toggling. Equal reads mean the erase is not running,
   and the PROM writes ``0xf0`` and starts the whole erase again. It makes
   three attempts in all, then fails.
4. It polls DQ7 with a delay of 1000 units between reads, up to 30,000 times,
   then reads each sector back to check that DQ2 is steady.

A failed erase makes the writer report error 6. The monitor prints "Error
updating environment variables in FLASH" and leaves the sector erased, so the
next reset loads the built-in defaults, which select the display console.

A part that gives other autoselect words is marked unknown, with settings
saving and the flash upgrade disabled and no halt (the codes are the usual
ones for the named part, *inferred*). The HAL erases the 8 KiB at
``0x7a000``. A failed write is error 6, and the environment is then rebuilt
from defaults at each start. The flash tool also reads a protection word of
the boot sector at ``0x7c004`` and leaves the boot block unwritten when it is
protected, and the update package's file adds a 512-byte text header that
the tool skips (*software expectation*, PROM 1.0006). The model implements the
commands above (*approximation*), with a persistent erasable backing store of
512 KiB at ``0xfff80000`` and the autoselect words ``0x20`` and ``0xd5``.
Chip erase, erase suspend, unlock bypass and the CFI query are not
implemented and reset the command state, because neither the PROM nor the HAL
sends them (*software expectation*).

The erase has three phases, all decided from the virtual clock when the guest
next touches the flash and never by a timer. A time-out window of 50 us opens
at each ``0x30`` and a further ``0x30`` restarts it (*inferred*, the AMD
command set; no datasheet is held). Any other command inside it aborts the
erase and leaves the data (*inferred*). When the window closes the sectors
are erased and DQ3 is set, DQ7 is clear and DQ6 and DQ2 toggle on every read
for 512 us per sector (*approximation*: the part is not held). Then the array
reads back as ``0xff``.

Two rules keep a slow host from changing what a polling guest sees
(*approximation*):

- The window stays open until the guest has read it once, and the erase stays
  busy for eight reads. The PROM needs one window read and three busy reads:
  the read that finds DQ3 set and the pair it compares for toggling.
- Both rules lapse once a phase has been due to end for 100 ms of virtual
  time, so a guest that waits and then reads the array sees the array. The
  100 ms runs from the nominal end of the phase (50 us after the last
  ``0x30``, or the end of the erase), not from the guest's last access.

Without ``-icount`` the virtual clock runs at host speed, so the 50 us,
512 us and 100 ms are host time. The read counts, not the times, make the
PROM's sequence independent of the host, and only while the guest runs again
within 100 ms. A processor that is not scheduled for longer than that between
a ``0x30`` and the first read finds DQ3 already set after no reads, which the
PROM counts as a failed attempt (step 1). It fails only if all three
attempts are hit. No such failure was seen in 360 lines under heavy host
load, but the model does not exclude it.

The eight reads, the 100 ms and the 512 us are not measured. A flash datasheet
or a capture of the PROM's erase on hardware would settle them. A guest run
with ``-icount shift=0`` executes the PROM's 3000 reads of DQ3 in less than the
50 us window, so the erase fails there (*approximation*; real flash reads
take longer than one instruction). What a guest that polls the window once and
then waits does is *unknown*, since no supported guest does it; a part
datasheet or a hardware capture of such a guest would settle it.

The model takes the raw 512 KiB image, from ``-bios``, whose writes are not
kept, or from ``-drive if=pflash``, whose writes are. The PROM's default
console is the display. When the environment sector of a ``-bios`` image is
erased, the machine fills it with a valid environment holding only
``console=d``, the first serial port (*approximation*).

Firmware start and hand-off
===========================

The boot block gives its segments 4 GiB limits by entering protected mode
once. It programs variable MTRR 0 write-protect over the flash window and
variable MTRR 1 write-back over 0 to 2 GiB, clears MSRs ``0x204`` to
``0x20e`` and sets only the enable bit E in MSR ``0x2ff``, so the fixed ranges
stay off. It then enables the cache, runs the self-test module and walks a
table of steps, with the step number written to port ``0x80`` first
(*software expectation*, PROM 1.1005; the boot block is byte-identical in the
five images read):

.. list-table::
   :header-rows: 1
   :widths: 12 88

   * - Step
     - Action
   * - ``0x02``
     - Clear 28 MTRR registers when the processor reports fixed-range MTRRs
   * - ``0x06``
     - Enable the cache
   * - ``0x10``
     - 26 Super I/O writes: activate devices 0 to 8, GPIO at ``0xfc0`` and
       power management at ``0xfc8``, power management register 1 bit 7
   * - ``0x12``
     - DMA controller set-up
   * - ``0x14``
     - 8259 set-up: master base ``0x08``, slave base ``0x70``, all masked
   * - ``0x1a``
     - Nine PIIX4 ISA bridge writes (above)
   * - ``0x1b``
     - PIIX4 power management base ``0xf80`` and enable
   * - ``0x2a``
     - Low five bits of ``+0x58`` set in both Lithium windows

After the steps the boot block:

1. copies the flash to ``0x80000`` and jumps into the copy;
2. there, reads bit 7 of port ``0xfb1``, and checks the whole-image record at
   flash ``0x79fe8``: its flag byte must be 1, the covered range must start
   at ``0x80000`` and the 32-bit word sum must be zero, and otherwise it
   loops forever, trying floppy recovery and waiting 5 s between tries;
3. tries floppy recovery once when bit 7 of port ``0xfb1`` is set. Recovery
   reads the first 16 root directory entries at LBA ``0x13`` and then
   contiguous sectors from the first cluster's LBA plus ``0x1f``, with no FAT
   walk, so a fragmented file fails, and a PROM image loads at most
   ``0x76000`` bytes;
4. copies 31 dwords of vector table from the flash to physical 0 and clears
   a work area at ``0x110000``, so RAM from 0 must be writable and no BIOS
   data page is expected;
5. expands the modules and enters the main module with RAM working to
   16 MiB, the processor time-stamp counter running, MSR ``0x2a`` readable
   and a write of 0 to MSR ``0x10`` accepted.

The main module then reads the board identification, sizes memory, maps its
windows, sets up Lithium, wakes the other processors and writes the
processor table, scans PCI, installs its devices, checks the processors and
memory, and brings up the display and console before its first message
(*software expectation*, PROM 1.1005). On the model PROM 1.1005 runs
its self-test and then its console on the first serial port, with the
environment above. It prints its diagnostic report, waits for
Esc, then reports that it cannot load a boot file and offers its menu. The
report passes the Cobalt display and DIMM speed checks, and fails the
first-start configuration check and the real-time clock check, which passed
in 3 of 30 runs on the model. The clock check compares the
seconds and minutes a self-test saved with a second read in the main module,
and prints "Real-time clock is not running!" when they are unchanged, so it
passes only if a second boundary falls between the two reads and depends on
the model's timing. The save is the first read of registers ``0`` and ``2``,
taken when the test list starts and stored in extended CMOS bytes ``0x1e``
and ``0x1f`` (index ``0x9e`` and ``0x9f`` with the NMI-disable bit); the PROM
writes registers ``0x0a`` = ``0x20`` and ``0x0b`` = ``0x02`` about 70 ms
later, and the check reads the time again after its PCI scan (*software
expectation*, PROM 1.1005 at ``0x1101ca0`` for the clock bytes, chips
``3bed10c1d586``; the order, the 70 ms and the read gaps are seen in register
and port traces of model starts). On the model the two reads were 0.14 to 0.27 s apart on TCG and
0.31 s on one KVM start, almost all of it the scan's 34,000 configuration
cycles. Whether the real board's
scan takes a second or more, which a reliable pass there would need, is
*unknown*; the model charges no time for a configuration cycle. A year
outside 1998 to 2040 counts too (*software expectation*, PROM 1.1005, chips
``3bed10c1d586``). With the stock environment, ``console=g``, the PROM takes
the display: it programs Arsenic for 1024 by 768 at 75 Hz, draws its screen
at ``0x2000000``, prints nothing on the serial port and waits for a keyboard
key at its Esc prompt without running the embedded BIOS on the model. To get
that console, boot the stock image from ``-drive if=pflash`` (``-bios`` fills
an erased environment with ``console=d``). The PROM reads its keyboard from
USB: a trace of the PS/2 controller's data and command accesses over that
run was empty, and Esc reached it only through ``-device usb-kbd`` on the PIIX4's
USB controller. With it, Esc clears the report, a dialog says
"Failed to start system: Unable to load bootfile", and the next key shows the
"Silicon Graphics 320 Visual Workstation" welcome menu. Keys after that, and
``-device usb-mouse``, changed nothing on the screen in the runs made: the
mouse sat behind a hub. Whether the PROM gives that hub an address is
*unknown*: the hub traces of the guest runs show the hub given address 4
before any guest driver starts (see :ref:`sgi-visws-guests`). A PROM-only run
stopped at the menu, with ``-msg timestamp=on`` and the ``usb_*`` trace
events, settles it.
Windows NT boots
through the PROM's ARC interface, so NT needs the firmware and is
unsupported without it. A Windows XP x64 guest is not covered: the processors
cannot run it, and whether it needs ACPI is unverified (chips quotes a Server
2003 article). Graphics, audio, video input and output, the analog video chips
and IEEE 1394 are on :ref:`sgi-visws-arsenic`,
:ref:`sgi-visws-rendering-engine`, :ref:`sgi-visws-lithium`,
:ref:`sgi-visws-video-io`, :ref:`sgi-visws-jack` and
:ref:`sgi-visws-ieee1394`.

The report and the pause follow these rules (*software expectation*, PROM
1.1005, chips ``3bed10c1d586``). The CMOS marker bytes ``0x7d`` = ``0xbb`` and
``0x7e`` = ``0x71`` select the factory autoboot mode. The PROM consumes the
marker when it reads it, so the mode works once, and it prompts "Type 'p' for
pause" and times out. Otherwise a soft failure waits for Esc. The report
appears in the diagnostic and extended modes even when every row passes, and
only the quick mode with no failure skips it, so a model that passes every row
is unattended in the quick mode alone. An unattended boot also needs the
self-test row ``0xe1`` to stay unrun, as it does: its flags carry no mode bit.
On the path after a self-test reset, extended CMOS byte ``0x8b`` with bit 1 set
makes the PROM store ``0xba`` in byte ``0x8c`` and enter its serial manager.

On the model a cold start lists the processor count, the core frequency and
the memory as changed, because the extended CMOS starts erased and the PROM
keeps its record of the last bank and processor configuration there
(*software expectation*, PROM 1.1005 at ``0x1101530`` and ``0x1101650``, chips
``3bed10c1d586``). After a ``system_reset``, or on a
second start with a file given as the PIIX4's ``drive``, only a wrong address
was reported. The address check passes with the default network address, so
from the second start the configuration check passes, and the clock check
fails in most runs, so the PROM usually waits for Esc. ``-machine
visws320,auto-continue=on`` (also on ``visws540``) writes the marker above at
every reset, and the PROM goes on by itself. It is off by default.

The PROM's V86 set-up runs only if the console setting does not begin with
``d`` or ``D``, a BIOS-skip setting does not begin with ``y``, the board is
newer than the second generation unless a setting overrides that, and either
the PCI scan found a function with an x86 option ROM or a DOS-boot setting
begins with ``y`` (*software expectation*, PROM 1.1005). A stock board
without such a card does not run it (*inferred*). When it runs (*software
expectation*, PROM 1.1005, prom-console-path page, not yet re-reviewed), the PROM:

- copies the 32 KiB BIOS image to ``0xf8000`` to ``0xfffff`` with plain stores,
  and saves the pages at ``0x1000``, ``0xf0000`` (32 bytes), ``0xf0020`` (32),
  ``0xf0e00`` (128) and ``0xffff5`` (10) to restore afterwards;
- makes the first megabyte present, writable and user-accessible in its page
  tables;
- for each function with an x86 option ROM, sets the command register to 2,
  writes the ROM base register with the address the bridge assignment
  reserved plus bit 0, requires a ``PCIR`` structure of type 0, copies the
  image to ``0xc0100`` and up (up to ten, ending below ``0xe8101``), clears the
  ROM base register and restores the command register;
- starts the BIOS as a virtual-8086 task at ``F000:FFF0`` by a task switch after
  programming its local APIC (above), and returns by a task switch back.

The PROM never calls an option ROM: the embedded BIOS does. The image is a
full 32 KiB real-mode BIOS, not a stub, copied to ``0xf8000`` to ``0xfffff``
and not to ``0xf0000``. Its start-up code holds a conventional option-ROM
scanner (``0xaa55``, a length in 512-byte units, a byte checksum, a far call
to offset 3) that runs for the segments ``0xc000`` to ``0xc7ff`` and
``0xe000`` to ``0xe07f`` and after a ROM copy loop, and a video-ROM test that
looks for ``0xaa55`` at 2 KiB steps from segment ``0xc000`` to ``0xc7ff`` and,
finding none, selects text mode 3 with no ROM. The boot block copies the
first ``0x1f`` interrupt vectors from flash, which points INT 10h at
``c000:0000`` and INT 13h and INT 19h at ``f000:c1fa``. The main module has no
scan of ``0xc0000`` to ``0xdffff`` of its own: its ``0xaa55`` compares test
disk boot sectors (*software expectation*, PROM 1.1005, unreviewed listing). Whether the
V86 task reaches the BIOS's start-up path, what answers INT 10h, whether the
scanner finds the copy at ``0xc0100``, which port accesses the monitor traps
or forwards and whether a VGA text mode is ever shown are *unknown*. The PROM
also writes an ACPI root pointer at ``0xf0020`` that
points to a root table with one entry and one fixed description table, with no
FACS, DSDT or MADT (*software expectation*, PROM 1.1005). Whether
a Windows 2000 loader uses it is *unknown*. The model supplies RAM there and
no table of its own (*approximation*).

To load the operating system the PROM calls the loader named by its
settings as a PE image with machine type ``0x14c``, with its sections at
their linked addresses masked with ``0x1fffffff``. The wrapper that calls the
loader returns status 16 when total RAM is below 64 MiB (*software
expectation*, PROM 1.1005). That never binds in this model, because the PROM
counts only 128 MiB banks and the model's floor is 128 MiB. The loader itself also
returns 16 when its text range is not inside a free memory descriptor. The
PROM's graphics memory allocation also fails below 64 MiB, and what that
leads to is *unknown* (*software expectation*, PROM 1.1005). It
calls the loader entry in flat 32-bit
protected mode with the stack at ``0x61ff0`` and cdecl arguments argc, argv
and envp, the firmware's own page tables still active, the ARC system
parameter block at ``0x1000`` with its vectors at ``0x1200`` and ``0x1300``, and
no other register set up (*software expectation*, PROM 1.1005).
Nothing in the PROM is specific to Linux or Windows.

ARC hand-off
------------

The PROM builds these before it calls the loader (*software expectation*,
PROM 1.1005, unreviewed: the chips ARC read has not been reviewed):

.. list-table::
   :header-rows: 1
   :widths: 24 76

   * - What
     - Contents
   * - System parameter block at ``0x1000``
     - ``ARCS``, length ``0x48``, version 1, revision 10, debug block and
       adapter count 0, vector lengths ``0x8c`` and ``0x3c`` with their
       addresses ``0x1200`` and ``0x1300``. The exception and TLB-miss fields
       are not written. The restart block at ``0x100c`` is not 0 when the loader
       is entered: the PROM chains an allocated ``0x228``-byte ``RSTB`` block
       (version 1, revision 10) and stores its address there. The writer runs
       once, early in the main module's start-up, not only just before the
       loader (*software expectation*, PROM 1.1005, ARC review not yet in the
       chips repository).
   * - Vector tables
     - The PROM copies ``0x8c`` bytes of static table to ``0x1200`` and
       ``0x3c`` bytes to ``0x1300``. The firmware vector has 35 entries, 0 to
       34, with entries 8 and 19 reserved. There is no entry for the
       test-unicode-character or display-status calls.
   * - Restart and reboot
     - Write 6 to ``0xcf9``, except on the 320 below revision 12 and the 540
       below revision 2, where the PROM sets bit 0 of Cobalt ``+0x18``.
   * - Power down
     - Does nothing on the second-southbridge case below. Otherwise it clears
       the PIIX4 power-button status, writes ``0x2000`` to ``0xf84`` and then,
       for Lithium generation 1 or more, writes ``0x8000ff00`` to bridge B's
       ``+0xf8`` and ``0x00120002`` to ``+0xfc``.
   * - System identifier
     - ``SGI-320_ARCx86_mp``, ``SGI-540_ARCx86_mp``, ``SGI-330_ARCx86_mp`` or
       ``SGI-530_ARCx86_mp`` by board type, with ``_mp`` always appended.
   * - System ID
     - Vendor ``SGI`` and an 8-character product id taken from the last four
       octets of the ``eaddr`` setting (its characters 6, 7, 9, 10, 12, 13, 15
       and 16)
   * - Revision information nodes
     - ``SYS TYPE`` is ``(inb(0xfb2) >> 2) & 0xf`` (0 to 3 are the 320, 540,
       330 and 530). ``BOARD REV`` is ``inb(0xfc0) & 0x7f``. ``COBALT`` is the
       byte at ``0xc2000008``. ``COBALT I/O`` is the Lithium generation.
       ``DISPLAY ENGINE`` is the low nibble of the dword at ``0xd0000000``.
   * - Memory descriptors
     - 20 bytes each: type, base page, page count, magic ``0x4b45565e``, next
       pointer. The first ``min(RAM, 32 MiB)`` is type 2 and each further range
       type 5. Graphics banks are type ``0x16``. The graphics allocation fails
       below 64 MiB, and between 64 and 128 MiB it uses a built-in 4 MiB and
       8 MiB pair.

If bridge B device 4 reads ``0x05961106`` (a VIA 596-style southbridge) the
PROM changes behaviour: ``SYS TYPE`` reads 0, ``BOARD REV`` reads ``0x20``,
power down does nothing and the IDE timing it writes differs. It also writes
``0x80002108`` to bridge B's ``+0xf8`` and a byte ``0x8a`` at ``+0xfd``, and
skips the IDE register ``0x44`` = 0 write and a register ``0x48`` write. The
model never presents that southbridge (*software expectation*, PROM 1.1005,
unreviewed ARC read, chips ``3bed10c1d586``).

The chips ARC section (``3bed10c1d586``) also records that the Cobalt
interrupt set-up writes every entry with ``vector | 0x18000`` and then clears
the mask bit on every vector with a registered PROM handler, so those entries
run unmasked until the main module masks all of them before the hand-off. It
reads the dwords at ``0xfe000000`` and ``0xd0000000`` on every boot, except that
``0xfe000000`` is skipped when the bus speed code is 66 (only the printed line
is gated, on code 100). Every ARC Read, Write and GetReadStatus checks the
power button, bit 8 of the PIIX4 power-management status at ``0xf80``, and can
jump to power-down, so the model must read that bit clear unless a power button
is pressed (*software expectation*, PROM 1.1005).

Boot devices
------------

The PROM registers drivers only for these PCI functions (*software
expectation*, PROM 1.1005, unreviewed): the PIIX4 power management
(``8086:7113``), the Intel 82557 Ethernet (``8086:1229``), UHCI USB
(``8086:7112`` and ``1106:3038``), PIIX4 IDE (``8086:7111`` and
``1106:0571``) and the QLogic ISP1080 (``1077:1080``). The only SCSI binding is
the ISP1080 PCI card, and there is none for a ``1077:1240`` or ``1077:1020``.
The floppy is reached through the legacy floppy controller.

PCI scan and assignment
-----------------------

The PROM, not the HAL, assigns every base address register and bridge window
before the operating system runs, through ports ``0xcf8`` and ``0xcfc`` (*software
expectation*, PROM 1.1005, prom-console-path page, not yet re-reviewed). The
order is:

1. The Lithium set-up, then the PIIX4 routing registers (``0x80808080`` at
   register ``0x60`` of ``0x80002000``) and ports ``0x4d0`` = 0 and ``0x4d1`` = 6.
2. The bus numbers: bridge B is bus 0 and is scanned first, then bridge A is
   bus 1 and any bus behind it.
3. Per bus, devices 0 to 31 and functions 0 to 7. A 16-bit read of register 0
   returning ``0xffff`` ends that device, so absent devices must read
   ``0xffff`` and not abort. Header-type bit 7 of function 0 decides whether
   functions 1 to 7 are tried. A class 6, subclass 4, header-type 1 function
   is a PCI-to-PCI bridge: it gets primary, secondary and subordinate numbers
   (``0xff`` while the scan recurses) and its own scan.
4. Per endpoint, the command register is read and rewritten with bits 3:2 set.
   Each of the six base address registers is written ``0xffffffff`` and read back
   to find its size, and the expansion ROM register is written ``0x0ffffffe`` and
   read back.
5. The interrupt pin is mapped through a per-device table to a PIIX4 PIRQ input
   and the chosen ISA IRQ, 11 for the first user of PIRQ 1, 2 or 3 and 10 for
   PIRQ 0, is written to the interrupt-line byte. The table covers devices 0 to
   3 on each root bus and none for device 4.
6. Assignment is bottom-up per bus: sizes packed largest first, memory from
   1 MiB (or the size if larger) in the root's own PCI memory space, I/O from
   ``0x1000`` on bridge B and ``0x9000`` on bridge A. Memory base registers
   get the PCI-side address, which is the CPU address minus ``0x80000000``,
   I/O base registers the port address, and the endpoint's command register
   gets bit 1 or bit 0. A bridge gets its I/O base and limit bytes, a disabled
   prefetch window and the upper 16 bits of its memory base and limit, and
   its command register is OR-ed with 5 for I/O and 6 for memory.

The model needs reads of absent devices that return ``0xffff``, working size
probing on every base address register, and bridges whose bus-number, base and
limit registers hold what is written. Whether ports ``0xcf8`` and ``0xcfc`` and
the Lithium window reach the same configuration space is *unknown*, but the
PROM relies on both reaching bus 0 device 4.

Linux, started by a loader, needs the following of the machine: a boot
parameter block with the memory size in kilobytes in its alternate-memory
field, since the kernel builds its own memory map and assumes 128 MB if the
field is 0; the processor table; the board identification; Lithium window
words; and the Cobalt blocks (*software expectation*). Linux does not read
an E820 map, an MP table or ACPI. The platform code was removed in Linux
3.15, so 3.14 is the last release that carries it.

Exact and tolerated accesses
============================

Every row is a *software expectation* of PROM 1.1005 that a model must
answer before the PROM's console is up, with what happens on any other
answer. The rows for flash program and erase, the real-time clock and the
Cobalt revision also rest on the HAL. "Exact" means a different value changes the path taken so that the
boot stops or the operating system sees something else. "Tolerated" means the
PROM flags, reports or ignores it. Widths are those of the instruction. Where
a row cites a register block, its page has the register.

.. list-table::
   :header-rows: 1
   :widths: 30 20 32 18

   * - Access
     - Expected
     - Any other answer
     - Class
   * - Flash reads, ``0xfff80000`` to ``0xffffffff``, 8, 16 and 32 bits, at
       reset and by the block copy
     - The image, readable before RAM works
     - Nothing runs
     - exact
   * - Flash autoselect and ``0xf0``
     - ``0x20``, ``0xd5``, then the array
     - Flash marked unknown. Settings and upgrade do not work. No halt.
     - exact to save settings, tolerated to boot
   * - Flash program and erase at ``0x7a000`` to ``0x7bfff``, 16-bit
     - AMD-style, persistent
     - Writes fail with error 6. Environment rebuilt from defaults.
     - tolerated to boot, exact to keep settings
   * - Environment block
     - Valid or erased
     - Erased or wrong sum loads built-in defaults
     - tolerated
   * - Whole-image record at flash ``0x79fe8``
     - Flag 1, zero word sum
     - Boot block retries floppy recovery forever
     - exact
   * - Self-test record at ``0x79fa8``
     - Consistent
     - Self-test skipped
     - tolerated
   * - Port ``0xfb1`` bit 7, 8-bit read
     - Clear
     - Floppy recovery each boot, password override
     - tolerated if clear
   * - Port ``0xfb2`` bits 2 to 5, 8-bit read
     - Board type, 0 for a 320 and 1 for a 540
     - Board name and wake-up wait change
     - exact for the intended model
   * - Port ``0xfc0`` bits 0 to 6
     - Board revision
     - The HAL's tables change
     - exact for the intended model
   * - Ports ``0xfb5``, ``0xfb7`` (read-modify-write), ``0x80``, ``0xed``,
       ``0x92`` bit 1
     - Plain latches, accepted
     - None
     - tolerated
   * - Lithium B window ``+0xf8``, ``+0xfc`` (32-bit, byte writes at
       ``+0xfc`` to ``+0xff``) to PIIX4 registers ``0x04``, ``0x4e``,
       ``0x60``, ``0x69``, ``0x76``, ``0x77``, ``0xb0``, ``0xb3``, ``0xc8``,
       ``0xcb`` and function 3 registers ``0x40``, ``0x80``
     - Accepted and held
     - A wrong power management base leaves ports ``0xf80`` to ``0xfbf``
       reading all ones
     - exact for ``0x40`` and ``0x80``, tolerated for the rest
   * - Ports ``0xcf8``, ``0xcfc`` (32-bit address, 8-bit data at ``0xcff``) to
       bus 0 device 4 function 0
     - The same registers as the window
     - CMOS marker and register ``0xcb`` bit 0 handling go wrong. No halt.
     - tolerated
   * - Lithium identification, ``0xfc000000`` and ``0xfd000000``, 32-bit
     - ``0x100210a9``
     - The bad word is recorded in CMOS and the row fails soft, not a halt.
       Bridge B is read only if bridge A matched.
     - exact
   * - PIIX4 identification: ``0xfd0000f8`` = ``0x80002000``, then read
       ``0xfd0000fc``
     - ``0x71108086``
     - The row fails soft
     - exact
   * - PIIX4 function 0 bytes ``0x09`` (once, result discarded), then ``0x90``,
       ``0x95``, ``0xb2`` and ``0x93`` through the bridge B window (address
       word ``0x80002000 | register``, the register's low two bits included).
       Each walk reads the dword and writes it back with one byte lane changed,
       lane = register & 3, for all ones, all zeros and a bit walked from
       ``0x01`` to ``0x80``, with a read of bus 0 device 4 register 0 between,
       then restores the dword (chips ``3bed10c1d586``)
     - Writable and holding every value in its lane. Whether the Lithium
       configuration window honours the low address bits is *unknown*, and if
       it drops them the walks fall on the dwords ``0x08``, ``0x90``,
       ``0x94`` and ``0xb0``.
     - The row fails soft
     - exact for the self-test
   * - Lithium B ``+0x58`` (mask 3, dummy read ``+0x5c``), ``+0xf8`` (mask
       ``0xfffffc``, dummy read ``+0xfc``) and ``+0x44`` (mask
       ``0x3f000000``, dummy read ``+0x48``), 32-bit
     - Hold the written bits. The read at ``+0xfc`` is a configuration cycle to
       the address left in ``+0xf8`` and must complete without an abort.
     - The row fails soft
     - exact for the self-test
   * - Lithium ``+0x08`` byte and ``0xff01c004``, 32-bit
     - Generation stamps, ``0x366c3dfb`` for generation 5
     - A zero byte at ``+0x08`` makes the PROM treat the board as
       generation 1. The main generation reader returns 6 above the last
       stamp and ``-2`` below the first, and a second reader returns 2, 3 or 4
       for the first, second and any larger stamp and ``-2`` otherwise, and sets the
       L2 cache and coherent DMA defaults from it. Callers compare unsigned, so
       ``-2`` counts as the newest. DMA bits and the audio store follow the
       generation.
     - tolerated, exact for the audio write
   * - Lithium ``+0x44``, ``+0x45``, ``+0x48``, ``+0x58``, ``+0x60`` to
       ``+0xdc``
     - Write then read back
     - None
     - tolerated
   * - Audio host control ``0xff001000``, 32-bit write of ``0x4100``, and
       on generation 5 117 dwords written into the four pages at
       ``0xff018000`` when the word at ``0xff01c004`` is at most
       ``0x36ffd62f``
     - Accepted
     - None
     - tolerated, exact for the Windows audio driver
   * - Cobalt revision ``0xc2000008``, 32-bit and byte
     - ``0xa0`` to ``0xaf``. ``0xa0`` or ``0xa8`` move the bank registers.
     - A revision outside ``0xa0`` to ``0xaf`` soft-fails the "Cobalt-I/O Bus"
       row. The bank registers are read at the wrong offset for ``0xa0`` and
       ``0xa8``.
     - exact
   * - Cobalt memory controller ``0xc6000000`` to ``+0x30`` and bank
       registers
     - Writable. Bank codes 3, 2 or 0 read back after the probe. ``+0x18``
       reads 0 after the ECC test. The register at ``0xc6000048`` reads with bit
       16 set.
     - Wrong bank codes give a wrong memory size. A non-zero ``+0x18`` marks a
       slot bad. The "DIMM Speed Check" row applies no fold: without bit 16 it
       soft-fails, and with bit 31 set as well it is fatal (``0xee`` on port
       ``0x80``, then the serial manager). On revisions ``0xa0`` and ``0xa8``
       the register is bank 0, so the row always fails there (chips ``3bed10c1d586``).
     - exact, and a model may preset them
   * - RAM at ``0`` to ``0xf60000``, ``0x110000`` to ``0x11ffff``,
       ``0x50000``, ``0xc0080``
     - Plain RAM, present before the probe
     - The probe marks banks absent
     - exact
   * - RAM probe at ``bank * 128 MiB + 64 MiB`` in 16 MiB steps, and the
       counters at ``0xc6000008`` and ``0xc6000010``
     - Working RAM, counters that change
     - No banks found, memory error
     - exact
   * - Loader text range, masked with ``0x1fffffff``
     - Inside a free memory descriptor
     - The load fails with status 16
     - exact
   * - Total memory
     - At least 64 MiB, which the model's 128 MiB floor always meets
     - The load wrapper returns status 16 and the graphics memory allocation
       fails, and what that leads to is unknown
     - exact, never binding here
   * - Self-test record bad, so the self-test is skipped
     - The model presets the bank registers, the UART and the CMOS itself
     - No memory is found
     - tolerated only with those presets
   * - Cobalt interrupt controller ``+0xffc``, 32-bit read-modify-write
     - Holds the field written
     - None
     - tolerated
   * - Local APIC registers ``0x20``, ``0x30``, ``0x80``, ``0xd0``, ``0xe0``,
       ``0xf0``, ``0x280``, ``0x300``, ``0x310``, ``0x320`` to ``0x370``
     - Standard behaviour, start-up and INIT broadcasts delivered
     - The other processors never appear and the count stays 1
     - tolerated for one processor
   * - MSRs ``0x17``, ``0x2a``, ``0x10``, ``0x11e``, ``0x200`` to ``0x20f``,
       ``0x250``, ``0x258``, ``0x259``, ``0x268`` to ``0x26f``, ``0x2ff``,
       ``0xfe``, and CPUID leaves 1 and 2
     - Readable and writable except the MSR ``0x10`` write under TCG, which
       is dropped (see the calibration paragraph above); time-stamp counter
       counts, signature the same on every processor
     - An unknown clock ratio is taken as 666 MHz in the boot block and 333 MHz
       in the report. A mismatch between processors is reported, not fatal.
       Leaf 2 with a zero descriptor byte makes ``hinv -v`` fault.
     - tolerated, leaf 2 fixed by the board for ``hinv -v``
   * - Super I/O ``0x2e``, ``0x2f``, ``0xfc0``, ``0xfc8``, ``0xfc9``
     - Index and data pairs accepted, logical devices 5 and 6 activated
     - The UARTs do not respond
     - exact for a serial console
   * - COM1 ``0x3f8`` to ``0x3fe``, COM2 ``0x2f8``
     - 16550: line status bit 5 ready, bit 0 data, modem status as a plain
       16550 reads
     - An absent UART reads ``0xff`` and the self-test goes on. The serial
       console does not work.
     - tolerated for the self-test, exact for a serial console
   * - CMOS ``0x70`` to ``0x73``
     - 128 and 128 bytes behind ``0xcb`` bit 0 set, and a separate RAM
       behind it clear, preset or erased
     - Invalid contents are reinitialised. With one RAM for both, the tag and
       marker land in the PIIX4's bytes and ``dumpcmos`` shows one RAM.
     - tolerated
   * - Real-time clock registers ``0x00``, ``0x02``, ``0x0a`` bit 7, ``0x0b``,
       ``0x0d``
     - Clock running, update flag toggling about once a second, a year from
       1998 to 2040, and a second boundary between the self-test's save of the
       seconds and minutes and the main module's re-read
     - "Real-time clock is not running!", a counted soft failure that stops
       at Esc, and a year outside the range sets one too (chips ``3bed10c1d586``). The speed
       fallback and the HAL's calibration need the toggle.
     - exact for the HAL, tolerated for the PROM
   * - PIIX4 power management ``0xf80`` (16-bit), ``0xf84``, ``0xf8c``,
       ``0xfb0`` to ``0xfb7``
     - Status clears on a write of one. Control writes of ``0x2000`` accepted.
     - Wake status bits that read set take the self-test's resume path
     - tolerated if status reads 0
   * - 8259 pair, ``0x20``, ``0x21``, ``0xa0``, ``0xa1``, ``0x4d0``, ``0x4d1``;
       DMA ``0x08``, ``0x0b``, ``0xd0`` to ``0xd6``
     - Accept initialisation
     - None
     - tolerated
   * - Floppy controller ``0x3f2`` and friends
     - Used for recovery and by the monitor's directory listing
     - None
     - tolerated
   * - Floppy status register A ``0x3f0``, bit 7, after READ ID
     - Set when the controller's result is ready
     - The monitor's floppy listing prints ``IO error`` when the bit reads
       set before the controller's result exists
     - exact
   * - Display identification ``0xd0000014``, 32-bit read
     - ``0x666``
     - The self-test's display register test fails, and every display driver
       (SGI's NT miniport and both Windows 2000 drivers) refuses to attach
     - exact for every display driver and the self-test
   * - Page ``0x00fff000``, 32-bit read
     - RAM
     - Use unknown
     - tolerated
   * - PCI configuration behind the bridges, bus numbers at ``+0x44`` and
       ``+0x45``
     - Standard header 0 and header 1 behaviour. Bus 0 is Lithium B.
     - Bridge assignment and the device scan misplace devices
     - exact
   * - Floppy, IDE, SCSI, USB and network adapters
     - Only the PIIX4 power management, Intel 82557, UHCI, PIIX4 IDE and
       QLogic ISP1080 functions (see "Boot devices")
     - The boot entry cannot be opened, "Invalid boot device"
     - exact for the chosen boot device
   * - Console setting
     - Lowercase ``d`` for the first serial port, ``g`` or ``G`` for a display
       with the full display set-up
     - Any other value selects the display and keyboard, and a value other
       than ``g`` or ``G`` freezes the display
     - exact for a serial console

.. _sgi-visws-guests:

Guests
======

What the guests did on the model: one boot per run unless a line says
otherwise, on the disks and machines named. A model run shows what the model
does, never what the hardware does, so a line carries a rating only where it
states a fact about the hardware, a shipped binary or a real machine.

NT 4.0 and SSE
--------------

On ``visws540`` the CPUID that NT 4.0 reads reports FXSR and SSE (``EDX``
``0x0383fbfd``). Stock NT 4.0 SP4 then never sets ``CR4.OSFXSR``: ``CR4``
reads ``0x90`` after logon, and the first SSE instruction (``xorps``) raises
illegal instruction ``0xc000001d``. SGI's NT 4.0 HAL (``halborg.dll`` 1.3)
clears the global-page bit of ``CR4`` around a reload of ``CR3`` (*software
expectation*, chips ``software/visws/hal-builds.md`` row ``VW-HAL-PRCB-03``,
which gives no image address). The kernel's ``CR4`` writes touch only the
global-page, page-size and virtual-8086 bits (*software expectation*, from a
disassembly of the shipped kernel whose image addresses were not recorded;
a re-read of the kernel settles them).

The OEM driver ``intlfxsr.sys`` from the Visual Workstation driver disc sets
``OSFXSR`` on SP4: ``CR4`` goes from ``0x90`` to ``0x290``, and SSE code runs,
including across thread switches. It changes that bit of ``CR4`` only;
``OSXMMEXCPT`` (``0x400``) stays clear. The run installed the file and its
registry values by hand, not with the disc's installer. With the driver, the
first five tests of the SGI GL test program run to exit without
``__GL_FORCE_KNI``, each checked only for completion.

The disc's copy of the driver does not run on SP6a: the System log holds a
warning from ``intlfxsr`` that the driver is supported only on Windows NT 4.0
Service Pack 4. Copying it over SP6a's own file of that name replaces the
working driver, and SSE stops: ``CR4`` reads ``0x90`` after the restart and
the SSE probe faults. SP6a installs its own driver for SSE: ``CR4`` reads
``0x290`` on a disk where the disc driver was never installed. Setting its
service to disabled puts ``CR4`` back to ``0x90`` and the GL test faults
again. That SP6a's driver is the same driver service as the disc's is
*inferred* from the replaced file, which keeps its name with another size
and date (6,352 bytes dated 11/18/99 against 6,416), and from that test.

Not run: KVM, SP5, the disc's own installer, a trace of the driver's SSE
paths, and pixel comparisons of the GL tests.

USB
---

The only USB software on the NT 4.0 install disc is ``sgiusb00.sys``
(*software expectation*, chips ``software/visws/ethernet-and-usb-input.md``,
section 2). Its interface matcher, at image address ``0x14920``, accepts
interfaces of class 3 (HID) only, a keyboard or a pointer, and rejects a hub
(class 9) or a disk (class 8) (*software expectation*, same page). Whether
the NT 4.0 guest disk, with SP6a applied, holds another USB driver or a hub
or disk driver is *unknown*; a listing of its ``system32\drivers`` directory
and its USB INF files settles it.

On ``visws320`` and ``visws540``, NT 4.0 SP6a does not see a USB disk behind
a hub, and no SCSI command reaches the disk (USB traces of both machines).
Every hub run, Windows 2000 included, opens with the same block before the
guest's own driver: the hub gets address 4, its descriptors are read, and it
receives SET_CONFIGURATION 1 and port power. NT 4.0's own traffic after that
is reads of the hub's device descriptor (18 bytes) and configuration
descriptor (127 bytes) and nothing more, so NT 4.0 never configures the hub.
The opening block comes from the PROM or the loader (*inferred*, because
Windows 2000 never loads ``sgiusb00.sys``; the trace has no timestamps).
With the disk on a root port of ``visws320``, the disk gets only port resets.
A USB pointer behind the hub does not move the NT 4.0 pointer on
``visws320``.

Windows 2000 SP4 has its own USB stack. A USB disk behind the hub passes a
3 MiB write, read-back and ``fc /b`` check on both ``visws320`` and
``visws540``.

Serial ports
------------

The PROM publishes one serial node, ``COM1``, and no second one (*software
expectation*, PROM 1.1005 string search, chips
``software/firmware/visws/prom-super-io-power-l2-hinv.md``, "Second serial port"). On
both machines the PROM's ``hinv -t -p`` lists one serial controller. On
``visws320`` the NT 4.0 registry node of that controller reads COM1 at
``0x3f8`` on IRQ 4, and the NT 4.0 registry and the Windows 2000 serial map
list COM1 only. On both machines ``mode COM2:`` reports an illegal device
name. The registry export of a real 320 has one serial controller of the same
shape, COM1 at ``0x3f8`` on IRQ 4, and lists COM1 only in its serial map
(*observed*). That the guests build their serial devices from the PROM's
tree is *inferred* from this behaviour.

RAM seen by the guests
----------------------

The RAM the OS reports is smaller than the ``-m`` size by a constant amount
at each size tried: 38,100 KB under NT 4.0 SP4 on ``visws320`` (256 MB,
512 MB and 1 GB), and 37,836 KB under Windows 2000 SP4 on ``visws540``
(512 MB, 1 GB and 2 GB) and ``visws320`` (1 GB), as NT Diagnostics and Task
Manager report it. The shortfall is 37.2 MiB under NT 4.0 and 36.9 MiB under
Windows 2000. A gap that does not change with size is a fixed reservation
(*inferred*); that does not exclude the HAL, the firmware's low memory or
kernel structures, and the 264 KB between the two systems is unexplained.

Graphics memory is one candidate. The HAL takes it from the firmware's
descriptor list in 4 MiB units (:ref:`sgi-visws-cobalt`), and the PROM's
default setting carves out 12 MiB (*software expectation*, chips
``software/firmware/visws/boot-path.md``, the graphics memory split), a third of the
shortfall. The model's setting was not read in these runs. The registry
export of a real 512 MB machine lists 455.1 MiB of RAM and nine reserved
ranges totalling 56 MiB (*observed*, cobalt
``devices/cobalt-graphics/board-data.md``), and no figure from a real
machine's Task Manager is available. What makes up the model's shortfall is
*unknown*.

Windows 2000 Server under TCG
-----------------------------

On ``visws540`` under TCG, the Windows 2000 Server GUI-mode install
sometimes restarts the machine at the COM+ registration step, before the
Finish page. Without a debugger, 12 passes at one processor (``-smp 1``) on
two builds of the model gave 10 finished and 2 restarts, and ``-icount``
passes gave both outcomes. Four passes at ``-smp 2`` and four at
``-smp 4`` all finished, which is too few to tell whether more processors
lower the rate. Two passes at ``-smp 1`` under a gdbstub with breakpoints on
the guest's system calls both restarted, so a debugger raises the rate. The
install is not a deterministic failure.

In the two traced passes ``setup.exe`` raised an access violation at the
start address of a thread that ``msdtctm.dll`` had created, after the DLL had
been unmapped. The fault is at ``0x73155304`` in one pass, where the thread
had run its first instruction before the unmap, and at ``0x73155300`` in the
other, where its first instruction came after it. The process then ended in a
stack overflow in the unhandled-exception filter. The guest then wrote 6 to
the reset port, which is the restart. The guest process that wrote it is
*inferred* to be ``winlogon``. A pass that logged CPU exceptions other than
page faults and device-not-available found none, and there was no triple
fault. The two orders point to a race between ``setup.exe``'s threads, with
no sign of a model fault (*inferred*).

On a Server disk installed under KVM, TCG boots at ``-smp 4`` to the desktop
with four processors counted, restarts and shuts down. A disk installed under
TCG at ``-smp 4`` boots the same way under TCG and under KVM. One KVM install
pass at ``-smp 1`` finished, and a KVM pass with hardware breakpoints ended
with the Setup window gone and the PROM on screen, so it is not a clean
comparison. Whether KVM restarts at a rate like TCG's is *unknown*; a dozen
or more untraced KVM install passes settle it. Why the main thread's unmap
runs before the new thread's first instruction is also *unknown*; a trace of
thread dispatch around the unmap in a restarting pass settles it.

Approximations and unknowns
===========================

Every behaviour the model supplies without a source is listed here, with what
would settle it. Chip behaviour is in the tables of the chip pages.

.. list-table::
   :header-rows: 1
   :widths: 34 16 50

   * - Behaviour
     - Rating
     - What would settle it
   * - The self-test's clock check fails on the model in most runs, because
       the PROM takes about 0.25 s between its two reads of the seconds
     - *unknown*
     - The real elapsed time between those reads on a real machine, which
       sets the rate of the memory controller's counter pair
   * - The IDE channels' interrupts go to Lithium by replacing the stock
       PIIX4's outputs after it is created, and the machine hands the PCI
       bus's interrupt hooks back to Lithium after the PIIX4 takes them
     - *approximation*
     - The PIIX4 model wiring its own IDE interrupts
   * - RAM contiguous from 0, with no way to make a hole, against the
       inferred groups at 512 MiB multiples
     - *approximation*
     - A PROM trace of a memory group starting at a multiple of 512 MiB, or
       an export from another configuration
   * - Only the newest wiring generation; board revision ``0x11`` for both
       models
     - *approximation*
     - A 540 export or boot log, and a capture from an older board
   * - CPUID leaf 2 is fixed to EAX ``0x03020101`` and EDX ``0x0c040843`` for
       both products, through two properties and a small carry in
       ``target/i386/cpu.c`` and ``cpu.h``, the board's only change to the
       CPU model
     - descriptors *established*, the register values for a real Pentium II or
       III *inferred*, the 540's second-level size *unknown*
     - A Pentium II or III's leaf 2 read from a part or listed in its
       datasheet, and the 540's Xeon second-level cache size
   * - The P6 second-level cache MSRs read 0 and ignore writes
     - *approximation*
     - A PROM trace of the cache hook, or the registers' values on a part
   * - 540 board identification byte and revision
     - *approximation*, *unknown*
     - A boot log or capture from a 540
   * - Slot number to device number, and the device 2 on a 540 bus 1
     - *approximation*, *unknown*
     - Board photographs or an export from a 540
   * - Where IEEE 1394, the SCSI option and the analog video option sit
     - *unknown*
     - A 540 export, board photographs
   * - Unclaimed addresses read as ones, no legacy VGA decode
     - *approximation*
     - The PROM's window decode and the Cobalt specification
   * - Lithium-side blocks and the 8 MiB bridge windows the PROM maps
     - *unknown*
     - A reading of the PROM code that uses them
   * - Whether the V86 task reaches the BIOS's start-up path, what answers
       INT 10h, whether the BIOS shows a VGA mode, which of its port accesses
       the monitor traps, and whether the scanner finds the option ROM copy at
       ``0xc0100``
     - *unknown*
     - Reading the V86 monitor and the BIOS's scan
   * - Real-time clock chip; 8254 output wiring; front-panel line
     - *approximation*, *unknown*
     - A board schematic or service manual
   * - Super I/O logical device layout, port addresses, interrupt steering
     - *approximation*
     - The NS87307 datasheet, or a PROM trace of its base writes
   * - PIIX4 reset values and the effect of the PROM's nine writes
     - *approximation*
     - The PIIX4 datasheet, a PROM trace
   * - Reset decode of the flash
     - *approximation*
     - The PIIX4 datasheet, or a bus capture
   * - Power off on the control write alone
     - *approximation*
     - A real machine, or the PIIX4 datasheet
   * - Reset triggers, and device state after reset
     - *approximation*, *unknown*
     - The PIIX4 datasheet, the Cobalt and Lithium specifications
   * - Flash sector sizes the model fixes
     - *approximation*
     - The part datasheet or the firmware's sector table
   * - Flash erase: 50 us window, 512 us per sector, eight busy reads, 100 ms
       stall limit
     - *approximation*, *inferred*
     - The part datasheet, or a capture of the PROM erasing on hardware
   * - Processor table written by the loader, local APIC identifiers, local
       vector tables of the other processors
     - *approximation*, *unknown*
     - A reading of the stub's hook list
   * - Processor type, count limits
     - *approximation*
     - The guides and a capture from each product
   * - Why the main thread's unmap of ``msdtctm.dll`` can run before a new
       thread's first instruction in the Windows 2000 Server install under
       TCG, and whether KVM restarts at a similar rate
     - *unknown*
     - A trace of thread dispatch around the unmap in a restarting pass, and
       a dozen or more untraced KVM install passes
   * - The RAM the guests lose against the ``-m`` size, 37.2 MiB under NT 4.0
       and 36.9 MiB under Windows 2000, and what makes it up
     - *unknown*
     - The banks the HAL publishes under
       ``HKLM\SYSTEM\CurrentControlSet\Control\SGICtrl\Memory``
       (``NumberOfBanks``, ``BankSizeNN``), read in a guest, and a run that
       changes the PROM's graphics memory setting and shows whether the
       shortfall moves with it
   * - The MSR ``0x10`` write under TCG: dropped, so the counter runs at the
       host's rate and the HALs calibrate to a different frequency each boot
     - *approximation*
     - A capture from a real board of the frequency the HAL stores, and of
       whether the processors' counters agree
