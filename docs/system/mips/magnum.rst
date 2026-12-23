.. SPDX-License-Identifier: BSD-3-Clause

.. _magnum:

MIPS Magnum R4000
=================

The ``magnum`` machine models a MIPS Magnum R4000, a Jazz-family workstation:
one R4000 processor, the RC4030 system controller, an ESP-family SCSI
adapter, a DS1225Y battery-backed NVRAM, an MC146818 real-time clock, a
DP83932 SONIC Ethernet controller, a G364 frame buffer, a keyboard
controller, a floppy controller and two 16550 serial ports. It runs on
``qemu-system-mips64el``. The processor executes Microsoft's unmodified
ARC firmware from its reset vector, and the ARC boot menu and the guest's
text mode are drawn on the frame buffer, not on a serial line. Windows NT 4.0
Workstation for MIPS (build 1381) installs from its CD and boots on the
model (*observed*). Whether other guests work is not claimed.

The machine is not an SGI product. It sits in the SGI machine catalogue
because the launcher takes its facts from that one record.

Behaviour that no source describes is an *approximation*, *inferred* or
*unknown*, and the sections below give each one with its evidence. The
ratings are the ones :ref:`sgi-ratings` defines. This page cites no Magnum
hardware manual, so it claims nothing as *established*: every statement
about what the machine does is a run of the model with the firmware and the
NT installer, which shows what the model and the software do, never what a
real Magnum does.

.. _magnum-firmware:

Firmware
--------

The qualified input is the 262,144-byte ``NTPROM.RAW`` whose SHA256 is
``93e41c72f77dcb7271e60c124d793e70800b6536cd8e1adf6d41372ed60e0e30``. It
prints "ARC Multiboot Version 174 (SGI Version 2.6)" and, from its setup
program, "JAZZ Setup Program Version 0.17" (*observed*). It is Microsoft's
image for the Jazz machines and is not distributed with QEMU. The model
loads it with ``-bios`` at ``0xfff00000`` and aliases the same storage at
``0x1fc00000``, where the processor's reset vector lands, and refuses a
file larger than 516,096 bytes.

The little-endian emulator is required. On ``qemu-system-mips64`` the same
machine starts the processor big-endian, the little-endian image never
initialises the display and the processor is off in unmapped code
15 seconds in (*observed*).

With no NVRAM contents the PROM prints "NVRAM is out of date or not
initialized", and after a key press offers only "Run a program" and "Run
setup" (*observed*). Its setup program writes the boot entries, which the
NVRAM keeps across runs (*observed*).

.. _magnum-processor:

Processor
---------

The model's default processor is an R4000 and the machine takes exactly one.
Its Config0 reads ``0x00020242`` from reset (*observed*), which has the
secondary-cache-absent bit set, so the record lists no secondary cache.
The 100 MHz clock is the model's 50 MHz reference clock times its multiplier
of two; no source gives the real part's clock, so it is an *approximation*.

.. _magnum-components:

Components and address map
--------------------------

========================== ====================== ======================
Physical start             Size                   Model backing
========================== ====================== ======================
``0``                      the RAM size           RAM
``0x1fc00000``             256 KiB                PROM (reset window)
``0x80000000``             0x1000                 RC4030 chipset registers
``0x80001000``             0x1000                 DP83932
``0x80002000``             0x1000                 SCSI adapter
``0x80003000``             0x1000                 Floppy controller
``0x80004000``             0x1000                 Real-time clock
``0x80005000``             0x1000                 Keyboard controller
``0x80006000``             0x1000                 Serial port A
``0x80007000``             0x1000                 Serial port B
``0x80009000``             0x2000                 NVRAM
``0x8000f000``             0x1000                 LED indicator
``0xfff00000``             256 KiB                PROM (high alias)
========================== ====================== ======================

The PROM touches the chipset registers and the LED within its first
instructions after the reset vector (*software expectation*, from an
instruction trace of the stock image). The model has no sound hardware and no USB, and a
parallel port exists only when a launch gives it a backend.

The two serial ports are ``-serial`` positions 0 and 1. Both stay silent
through the ARC menu (*observed*, 20 seconds, both written to files), so a
launch has no serial transcript to follow. The catalogue's console is
therefore ``display``, and the ports stay listed as serial lines. Whether a
PROM setting moves the console to port A is *unknown*.

.. _magnum-memory:

Memory
------

The model refuses more than 256 MiB (*observed*, ``-m 257`` and ``-m 512``).
The stock PROM is the stricter limit. With the installed system and a SCSI
disk at id 0, each size below was started once:

========================= ===================================================
``-m`` (MiB)              Result
========================= ===================================================
8, 16, 80                 No display: the PROM stops in its LED loop
                          (*observed*)
32, 48, 96, 112, 160      "Memory Error. Self-test failed." (*observed*)
64, 128, 192              The ARC menu and NT 4.0 up to its logon prompt
                          (*observed*)
224, 256                  The memory test never prints a size; the processor
                          stays at one address for four minutes
                          (*observed*)
========================= ===================================================

The catalogue offers 64, 128 and 192 MiB and defaults to 128. A machine
started with ``topology=``, ``nodes=``, ``population=`` or ``processor=`` takes
only those; plain ``-M magnum`` takes any size up to 256 MiB. The sizes
between the ones listed were not tried, and whether the PROM's 64 MiB step
is its rule or a coincidence of the sizes tried is *unknown*. Why 224 and 256
MiB hang is *unknown*.

.. _magnum-scsi:

SCSI
----

The model has one SCSI adapter on bus ``scsi.0`` (``scsi-hd`` and
``scsi-cd`` devices attached there with ``bus=scsi.0``, *observed*) whose own
id is 7, so targets 0 to 6 take devices. The PROM boots the disk at id 0 (*observed*,
installed NT disk). Every run above attached its disk there; another id for
the boot disk was not tried.

The PROM finds a CD-ROM wherever it is. With the NT 4.0 Workstation CD at
id 1, 2, 3, 4, 5 or 6 and a disk at id 0, running ``cd:\mips\arcinst``
from "Run a program" brought up the installer's menu every time
(*observed*, one run each). With the CD at id 3, NT Setup ran start to
finish through its text mode and file copy to its restart, and the restarted
system began graphical setup from the CD (*observed*). So the id 2 that
earlier runs used is not required, and a CD takes any free id.

.. _magnum-nvram:

NVRAM
-----

The DS1225Y holds 8,192 bytes and keeps them in a file named by the
``ds1225y.filename`` global, which the machine writes through on every byte.
The device has no block node, so a launch passes ``-global
ds1225y.filename=PATH`` and not a ``-blockdev``. A file shorter than 8,192
bytes prints "short read" and a longer one is cut to 8,192 (*observed*).
The PROM's boot entries survive a cold restart through the file
(*observed*). Without the global the NVRAM is lost at exit.

.. _magnum-clock:

Clock
-----

The real-time clock keeps BCD registers with a year base of 1980. The PROM
reads them as if they were binary: its setup program shows the clock as
``7-8-2001 5:18:49 PM`` for a start date of 1995-07-08 11:12:13, and as
``17-38-2050 2:52:82 AM`` for a day in November 2026 (*observed*). Months
and days written with one digit survive the misreading, and this is the
only link found between that date and the PROM.

The PROM does not limit the date it starts at. The ARC menu came up with the
installed NVRAM and a start date of each of 1970-01-01, 1979-12-31,
1980-01-01, 1985-01-01, 1990-01-01, 1994-12-31, 1995-07-08, 1999-12-31,
2000-01-01, 2010-06-15, 2026-11-25, 2038-01-19, 2079-12-31, 2080-01-01,
2099-12-31 and 2100-01-01, and with the host's clock and no start date
(*observed*, one run each, ``-rtc base=...,clock=vm`` for each). With the
host's clock, NT Setup's text mode and the installed system's boot to logon
behaved as with a 1995 date (*observed*). NT shows "Invalid System Time" at
logon under the host's clock and under a 1995 date alike (*observed*), so the
date it reads is not repaired by a base the PROM does not need. The catalogue
therefore sets no start date: the default is the host's clock, and
``vm`` is accepted too (*observed*, 1995 and 2026 dates). Instruction
counting was not tried and is not offered (*unknown*).

.. _magnum-network:

Network
-------

The machine has one DP83932 SONIC Ethernet controller. ``-nic
user,model=dp83932`` starts with it present (*observed*, every run above).
Whether NT's driver brings it up and whether the PROM can boot from it are
*unknown*. The machine has no identity chip and no ``mac`` property: the
controller takes the address its ``-nic`` names, and with none QEMU's default
``52:54:00:12:34:56``, which every such machine shares. No source gives the
address of a real Magnum, so the catalogue lists the NIC as derived and a
launcher makes the address: the network's ``emu-id-prefix`` (``52:54:00``,
QEMU's own locally administered prefix) followed by an emu-id of 0 to 4095 as
24 bits, named on the ``-nic``. That keeps two machines on one host apart and
claims nothing about a real unit (*approximation*). The emu-id sets the
address and nothing else.

The machine has no identity inputs (``emu-id``, ``serial`` and ``hostid``)
and no host id, so the catalogue's host-id source is ``none`` and a launcher
refuses them.

Model limits
------------

- The R4000's clock and the absence of a secondary cache are the model's
  choices; the first is an *approximation*.
- The PROM reads the clock as binary registers, so any date it shows is
  wrong unless its digits agree.
- The screen stays black after NT's mode switch until a key reaches the
  guest (*observed*), because the display shows nothing before the guest's
  first write to it.
- The PROM reads a frame-buffer register at ``0x102000`` that the model does
  not implement, and QEMU logs an invalid read (*observed*).
