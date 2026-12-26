.. SPDX-License-Identifier: BSD-3-Clause

.. _prism-graphics:

Prism graphics: a pipe behind each TIOCA
========================================

The ``prism`` machine can fit two graphics pipes, each an ATI R420 (FireGL
X3-256) card of two PCI functions on the PCI bus of one of its two TIOCAs
(:ref:`sgi-tioca`), so that the stock PROM and Linux enumerate them. This page
says "the pipe" for either; the two are alike. The pipe is the ``ati-r300`` device
with ``product=x3`` and its second function, ``ati-r300-secondary``
(:ref:`sgi-ati-r300`). The catalogue has a slot for each, in the way the Onyx
4's G2 pipes are slots (:ref:`sgi-sn-graphics-pipes`): ``xg2n-pipe`` at
``bus=tioca-pci,addr=0``, which the machine fits unless ``-vga none`` or a
graphics ``-device`` is given, and ``xg2n-pipe-1`` at
``bus=tioca1-pci,addr=0``, which is empty by default. A ``-device
ati-r300,bus=tioca-pci,addr=0,product=x3`` is filled in with the slot's facts
(below), and a second one on ``tioca1-pci`` gives the machine a real Prism's two
heads (:ref:`prism-machine` has the command). Each slot also
offers the R350 (FireGL X2, ``product=x2``); ``-device
ati-r300,bus=tioca-pci,addr=0,product=x2`` fits that. The
machine and its flags are on :ref:`prism`. The bridge's GART and AGP aperture
are modelled (:ref:`sgi-tioca`), so the card's command processor fetches its ring and
indirect buffers through them as Linux's ``radeon`` driver arranges, and the
card draws as far as ``ati-r300`` already does. Linux's ``radeon`` probes the
card on the model and makes a frame buffer (:ref:`prism-graphics-linux`); the
AGP path below is also checked by register-level tests.

Facts are rated *established*, *observed*, *software expectation*,
*inferred*, *approximation* or *unknown*, as on the other SGI pages. Three
captures of Prisms are held: a public ``lspci`` listing of a six-pipe Prism
(Linux 2.4 with a vendor driver), the public 2019 serial boot logs of a Prism,
which print the base addresses of one pipe, and the 2026-11-01 capture of a
two-pipe Prism (:ref:`prism`), whose ``lspci -vvv -xxx`` gives the whole
configuration space of both cards. The two public ones are what is *observed*
here, of those systems only. The 2026-11-01 capture is unpublished, so what
rests on it alone is *inferred*. What the PROM and Linux need is a *software
expectation*.

A real Prism carries the FireGL X3-256, an ATI R420: six pipes of the listing
read ``R420 JM [FireGL X3]`` at ``1002:4a4d``, and the vendor driver's renderer
string is ``FireGL X3-256`` (*observed*). The SGI guide's captions also name a
FireGL X2PRO-256, an R350, as another Prism option (*established* as a
caption; no capture shows its PCI ID). The model therefore fits the R420 by
default and offers the R350 as the alternative.

Sources
-------

- chips ``platforms/sn2/prism-pipe-enumeration.md``,
  ``software/firmware/snprom/efi-vga.md``, ``devices/tioca/gart-and-agp.md``
  and ``platforms/sn2/prism-r420-vs-r350.md`` at ``93f6e28c``: the stock PROM
  (firmware registry entry ``firmware/snprom-10.54/shub1snprom.bin``, SAL
  5.04), the EFI it carries, and Linux's ``sgi-agp``, ``tioca_provider`` and
  ``radeon`` drivers, read for what a pipe must report. The page cites the
  PROM by image address.
- The PCI ID list snapshot of 2026-10-01 for the R350's two card IDs, and
  :src:`voyager 0fbb8b40 software/linux-sn2/r420-delta.md` for the R420's:
  what a Prism lists and logs, and what Linux and Mesa need on an R420.
- chips ``devices/tioca/gart-and-agp.md`` at ``bef01319`` and
  :src:`voyager b4f5b41 software/linux-sn2/radeon-r350-probe-and-modeset.md`:
  what Linux ``linux-sn2`` commit ``eb5ca12536d3`` (the kernel of the T2 Linux
  live image) and its ``radeon`` and ``sgi-agp`` drivers read from the bridge
  and the card while binding an AGP R350, in order, and what its connector
  detect and mode set need of the card. Nothing from the image was run.

Topology
--------

Each pipe is the only device on its TIOCA's PCI bus. The TIOCA's configuration
window has no device-number field, so the pipe is device 0 and its two
functions are ``00.0`` and ``00.1`` (*software expectation*: PROM image
address ``0xffb7b520``). The PROM probes function 0 and goes on to functions 1
to 7 only when function 0's header type has bit 7 set (*software
expectation*), so function 0 is a multifunction device. Two functions is
*observed*: both public captures show a second
function, and the third agrees. The real Prism's TIOCAs are on corelet 2 of their TIOs, as the model's
are (*inferred*, :ref:`sgi-tio`).

Identity
--------

.. list-table::
   :header-rows: 1

   * - Field
     - Function 0
     - Function 1
     - Rating
   * - Vendor, device
     - ``1002:4a4d`` (R420 JM, FireGL X3)
     - ``1002:4a6d``
     - *observed* (both, in the listing of a six-pipe Prism); the R350
       alternative is ``4e4b`` and ``4e6b``, *inferred* (below)
   * - Class
     - ``0x030000``, VGA-compatible controller
     - ``0x038000``, display controller, other
     - *observed* (both, in the listing); *software expectation* (function 0:
       the PROM, the EFI's VGA driver and ``sgi-agp`` require exactly this)
   * - Header type
     - ``0x80``, multifunction
     - ``0x00``
     - *software expectation* (the PROM's probe needs bit 7)
   * - Revision
     - ``0x80``
     - ``0x80``
     - *observed*
   * - Subsystem
     - ``1002:4a4d``, repeated at ``0x4c``
     - ``1002:4a4c``, and 0 at ``0x4c``
     - *inferred*: no public capture prints it, so it rests on the unpublished
       2026-11-01 capture
   * - Status
     - ``0x02b0``: capabilities, 66 MHz, fast back-to-back, medium decode
     - same
     - *inferred*
   * - Interrupt pin, minimum grant
     - INTA, 8
     - none, 8
     - *inferred* (the bytes at ``0x3d``; ``lspci`` prints this kernel's pin
       letters one too high)
   * - Capability list
     - AGP at ``0x58``, then power management at ``0x50``
     - power management at ``0x50``
     - *inferred*. Function 1 also has the AGP capability's bytes at ``0x58``,
       outside its list, which the model leaves out
   * - BAR 0
     - 128 MiB prefetchable memory
     - 128 MiB prefetchable memory
     - The size is *observed* (a public 2019 boot log); the addresses are
       *inferred* (``0x08000000`` for one function and ``0x10000000`` for
       the other); the board's real memory is 256 MiB (``CONFIG_MEMSIZE`` reads
       ``0x1000_0000``, *inferred*) and why the BAR is half of it is *unknown*
   * - BAR 1
     - I/O
     - 64 KiB memory
     - *inferred* (function 0's is 256 bytes of I/O)
   * - BAR 2
     - 64 KiB memory, the register window
     - none
     - *observed* (the log's 64 KiB for function 0)
   * - Expansion ROM
     - none, or the image ``romfile`` names
     - none
     - *inferred* (function 0 has a 128 KiB ROM; QEMU ships no image of it)

The R350 alternative (``x2``) keeps QEMU's default subsystem ``1af4:1100`` and
has no power management capability: no capture shows one.

Function 1's two BARs are decoded and have nothing behind them: reads give
zero and stores are dropped, with a ``-d unimp`` log line. What the second
function is for is *unknown*, an *approximation*; its sizes are what the
PROM places. The R350 alternative has the identity of the Onyx 4's X2 and no
BAR on function 1: ``4e4b`` with class ``0x030000``, and ``4e6b`` with class
``0x038000`` (*inferred*: every listed pair of the family differs by ``0x20``;
no source gives either ID for a Prism), revision ``0x00``, a 128 MiB BAR 0 and
no BAR on function 1.

.. _prism-graphics-slot:

The slot's facts
----------------

Each of the catalogue's two slots offers the ``voyager`` products ``x3`` (the
FireGL X3-256, the default) and ``x2`` (the FireGL X2) with five facts that the
Onyx 4's G2 slots leave to the card's own defaults. QEMU fills each in for a
pipe that leaves it unset and refuses another value, so the default pipe and a
``-device`` are the same card, and none is a launch input:

.. list-table::
   :header-rows: 1

   * - Fact
     - Value
     - Why
   * - ``vram-mib``
     - 128
     - BAR 0 is 128 MiB on real Prisms, for both functions; see below
   * - ``agp``
     - on
     - the PROM reads and gates on the AGP capability
       (:ref:`prism-graphics-agp`), a *software expectation*
   * - ``vga-posted``
     - on
     - the PROM's text console needs the card in colour text mode
       (below), a *software expectation*
   * - ``secondary-function``
     - on
     - real cards have two functions (*inferred*, above)
   * - ``monitor``
     - dvi (vga on the R350)
     - a CRT on the first DVI-I connector, so Linux finds ``DVI-I-1`` connected
       (:ref:`prism-graphics-radeon`); a FireGL X3 has only DVI-I connectors.
       Fitting a CRT is the model's choice, whether a Prism has one is *unknown*

The real card has 256 MiB of memory behind a 128 MiB BAR: ``CONFIG_MEMSIZE``
reads ``0x1000_0000`` on both cards of the captured Prism (*inferred*), and a
public 2019 boot log shows the 128 MiB BAR (*observed*). The Prism guide's text gives the X3-256 the same
256 MB (*established* as text), and the Onyx 4 user's guide gives 256 MB a pipe on
the FireGL X2 (:src:`007-4634-002`; *established* for that board). ``ati-r300``
ties BAR 0 to the memory it models, so it cannot show both. The slot therefore
models what the PROM sees,
128 MiB, and the Onyx 4's pipes keep the card's 256 MiB. Both products are
rated ``approximated`` and their limitations list this, the monitor, the missing
option ROM and what is *unknown* of the TIOCA's GART fetches
(:ref:`sgi-tioca`). The ``x3`` product also lists what the secondary function's
BARs are for and
``CONFIG_MEMSIZE``; the ``x2`` product lists that no source gives its secondary
ID or class and that a real Prism carries an R420, not this board.

The PROM never tests vendor or device ID: it prints them and stores function
0's in its configuration record (*software expectation*). It sizes each BAR
and the expansion ROM from what the function reports, places them from
first-fit pools and writes ``7`` to the command register when they all fit
(*software expectation*). A function with no expansion ROM reads 0 from the
ROM BAR, which the PROM and the EFI take as "no ROM" (*software expectation*).
The real board has a 128 KiB ROM (*inferred*), which SAL_B would run through its
x86 emulator for a VGA function (*software expectation*).

.. _prism-graphics-agp:

The AGP capability
------------------

Function 0 carries a capability with ID 2 at ``0x58``, the first the capability
pointer at ``0x34`` reaches (*inferred*). The PROM tests for ID 2 and then reads the status dword
at capability offset 4 (*software expectation*: image address ``0xffb7ae16``
for the test, ``0xffb7b250`` for the routine). It requires status bit 3 (AGP
3.0 mode) and bit 1 (8x transfers) both set: ``status & 0xa == 0xa`` at
``0xffb7b366``. Otherwise it prints "Function is not AGP 3.0 and 8x capable,
running bus in PCI mode" and leaves the bridge and the card alone (*software
expectation*). The model reports:

.. list-table::
   :header-rows: 1

   * - Offset
     - Value
     - Meaning
     - Rating
   * - ``+0``
     - ``0x02``
     - capability ID
     - *software expectation*
   * - ``+2``
     - ``0x30``
     - version 3.0 (major in bits 7:4, minor in 3:0; the PROM prints it but
       tests nothing on it)
     - *inferred*
   * - ``+4``
     - ``0xff00021b``
     - status: 4x and 8x (bits 0 and 1), AGP 3.0 mode (bit 3), fast writes
       (bit 4), sideband addressing (bit 9), 256 requests (bits 31:24); the
       64-bit bit (5) is clear
     - *inferred* on both cards
   * - ``+8``
     - ``0x00000000``
     - command, writable in the rate, fast-write, enable, sideband,
       calibration, request-size and queue-depth fields; the 64-bit bit (5)
       reads 0
     - *inferred* (a card reads ``0x7d00_6302`` after the PROM's write);
       *approximation* (the reset value, and that the other fields are kept)

The PROM writes ``0x7d006322`` to the command register (*software expectation*:
``0xffb7b496``): queue depth 125, request size 3, sideband addressing, AGP
enable, 64-bit addressing and the 8x rate, with fast write clear. The card does
not offer 64-bit addressing and does not keep that bit. The model
stores the written fields and does nothing with them. Bit 17 of the status
(isochronous transfers) is clear, so the PROM does not write capability
offset ``0x20``.

The capability is the card's own; the bridge's side of ``agpmode=8`` is in
:ref:`sgi-tioca`. With the capability present and AGP 8x reported, the PROM
sets the TIOCA's calibration field from status bits 12:10 and the Linux
``sgi-agp`` driver finds the class ``0x030000`` function with an AGP
capability, as it needs to (*software expectation*). Linux's ``radeon`` does
not need the card's status to say 8x: with ``agpmode=8`` it sets the 8x bit in
the mode it passes itself, and the status only picks a default rate that
``agpmode=8`` overrides (*software expectation*).

.. _prism-graphics-radeon:

The AGP path and the radeon probe
---------------------------------

The T2 live image's own configuration loads ``agpgart`` and ``sgi-agp`` before
``radeon`` and passes ``agpmode=8``; with the default (``agpmode=-1``) radeon
forces PCI GART mode on an AGP card, which the image's configuration file
says panics the machine (*software expectation*). Its kernel has no other
framebuffer driver for the pipe, so a framebuffer console after boot means the
``radeon`` probe below succeeded. The model is built so that each step finds
what it reads; a table row says what the model gives and how sure that is. The
rows are what a driver needs; what runs showed follows the table.

.. list-table::
   :header-rows: 1

   * - radeon step
     - What it reads or needs
     - The model
     - Rating
   * - Match and AGP detection
     - the board's alias (``1002:4a4d`` for the R420, ``4e4b`` for the R350),
       not the secondary's; a function with an AGP capability gets AGP mode and
       needs a bridge ``sgi-agp`` registered on its bus
     - function 0 has the board's ID and the capability; the secondary matches
       nothing and is left alone
     - *software expectation*
   * - Bridge mode
     - an aperture of at least 32 MiB; mode ``0x7d00022a`` into ``agp_enable``
       (the card's status feeds only the default rate)
     - 1024 MiB at ``0x8000_0000`` from the TIOCA (:ref:`sgi-tioca`); the card
       keeps its command bits 31:24, 15:13, 9:8 and 1 for ``sgi_tioca_agp_enable``
     - *software expectation*
   * - AGP status through the register window
     - on a chip up to the RV350 it reads ``0xf5c`` and ORs in the 3.0 bit, so
       any value works
     - the register window does not mirror configuration space: a read at
       ``0xf5c`` returns what was stored (0 at reset) and the second AGP base at
       ``0x15c`` takes a store, both as plain storage (:ref:`sgi-ati-r300-monitor`)
     - *software expectation* for the use, *approximation* for the model
   * - Posted test
     - ``CRTC_EN`` (bit 25) in ``CRTC_GEN_CNTL`` (``0x50``) or
       ``CRTC2_GEN_CNTL`` (``0x3f8``), else a non-zero ``CONFIG_MEMSIZE``
       (``0xf8``); unposted with no option ROM the probe fails
     - ``CONFIG_MEMSIZE`` reads the board memory from reset and keeps it
       across a reset, so the card counts as posted with no ROM; both
       ``CRTC_EN`` bits read clear
     - *software expectation* for the test, *approximation* for the values
   * - VGA misc alias
     - a byte read and a store at ``0x3c2`` that clears the VGA RAM enable,
       taking the posted text mode away
     - not mapped to the VGA core: a byte access there is stored and does not
       reach it, so the text mode stays
     - *software expectation* for the driver, *approximation* for the model
   * - Sanity reads
     - ``CP_CSQ_CNTL``, ``CP_RB_CNTL`` and ``SCRATCH_UMSK`` are written back
       only when non-zero
     - all three reset to 0
     - *software expectation*
   * - GUI idle and reset
     - ``RBBM_STATUS`` low seven bits at least 64, then bit 31 clear; the soft
       reset runs only if bit 31 is set
     - reads ``0x40`` when idle, so the reset is skipped
     - *software expectation* for the wait, *approximation* for the value
   * - Memory controller
     - ``MEM_CNTL`` bits 1:0, ``CONFIG_APER_SIZE``, ``CONFIG_MEMSIZE``;
       ``MC_FB_LOCATION``, ``MC_AGP_LOCATION`` and ``AGP_BASE`` written;
       ``MC_STATUS`` bit 4 polled
     - channel field 0; the sizes the board memory; the three locations store
       and read back; the status reads idle at once
     - *software expectation*
   * - Clocks
     - ``SCLK_CNTL`` through the PLL index and data pair; ``PPLL`` and
       ``P2PLL`` reference-divider bit 15 polled with no bound
     - the bit reads clear after its write; every other PLL word resets to
       0, so the default engine and memory clocks read 0, which radeon's
       power management skips
     - *software expectation* for the polls, *approximation* for the zeros
   * - Microcode, ring and tests
     - 256 microcode pairs; a ring and indirect buffers in the aperture (the
       card fetches them through the GART); write-back off, so the scratch
       register is polled
     - the pairs are accepted and not executed; the command processor reads the
       ring and indirect buffers through the card's DMA, so the bridge's table
       decides what it reaches; an invalid entry stops the stream and latches
       the bridge's error
     - *software expectation* for the use, *approximation* for the microcode
   * - Surfaces in the aperture
     - Mesa's readback staging buffer and texture uploads are GTT buffers: the
       colour, depth and texture offsets of a draw are addresses in the window
       ``MC_AGP_LOCATION`` names
     - the engine draws into and samples them through the card's DMA, so the
       bridge's table translates every access (:ref:`sgi-ati-r300-gtt`)
     - *software expectation* for the use, *inferred* for the decode
   * - Interrupt
     - the legacy INTA line, shared, and ``GEN_INT_STATUS``
     - INTA reaches the bridge's INTA destination (:ref:`sgi-tioca`)
     - *software expectation*
   * - Connector detect
     - with no ROM the generic table of a DVI-I, a VGA and an S-video connector,
       with SGI's ROM its table of two DVI-I and an S-video connector; one is
       connected when its DDC pad acknowledges address ``0x50`` and serves an
       EDID header, and a forced detect may use the DAC comparator
     - the slot fits a CRT on the X3's first DVI-I connector (``monitor=dvi``):
       the DDC pad's pin levels follow an I2C slave serving a 1024 by 768 EDID,
       so ``DVI-I-1`` reads connected and the others read disconnected, with the
       ROM or without (:ref:`sgi-ati-r300-monitor`). The R350 has it on the VGA
       connector (``monitor=vga``), ``VGA-1``
     - *software expectation* for the driver, *approximation* for the monitor:
       whether a Prism has one is *unknown*
   * - Mode set
     - the legacy CRTC PLL code loops until the update bits clear; every cursor
       hide goes through ``MM_INDEX`` and ``MM_DATA``; the gamma ramp is 256
       writes of ``PALETTE_30_DATA``
     - the update bits clear, and those registers take what the driver writes
       (:ref:`sgi-ati-r300-monitor`); the card shows the mode through the
       console of its first head
     - *software expectation* for the driver, *approximation* for the model

On the R420 (the default pipe) the same driver takes its R420 path
(:ref:`sgi-ati-r300-r420`, all *software expectation*): ``r420_init`` accepts
the card with or without a BIOS and does not clear the VGA render bit, so the
text window at ``0xb8000`` stays enabled after the probe; it never reads the AGP
status through the register window; it loads ``R420_cp.bin`` ("Loading R400
Microcode"); it reads ``GB_PIPE_SELECT`` and reports "radeon: 4 quad pipes, 1 z
pipes initialized" where the R350 reports 2 and "Z"; and it writes
``GA_ENHANCE``, ``SU_REG_DEST``, ``GB_TILE_CONFIG`` and the resync pair that the
R350's path does not. The model has each register those writes name.

In a model run of the R420 pipe (the T2 live image's Linux, ``init=/bin/bash``,
``modprobe sgi-agp; modprobe radeon``, with the default pipe), the PROM placed
the BARs as the 2019 log lists them (function 0's BAR 0 at ``0x08000000`` and
BAR 2 at ``0x00100000``, function 1's at ``0x10000000`` and ``0x00110000``; a
first-fit pool gives these, so it is not a second source), and ``radeon`` bound
``R420 0x1002:0x4A4D`` with revision ``0x80``, printed "radeon: 4 quad pipes, 1 z
pipes initialized" and "Loading R400 Microcode", passed the ring and
indirect-buffer tests, found its CRT (then on the VGA connector), made ``/dev/fb0`` and showed a
pattern written to it on the first head. A raw-DRM clear and two triangles,
Mesa 26.2.4's gallium driver with its defaults (all 16 GLES programs, one of them a
banked fragment program of over 64 instructions)
ran with no refused register, no bus fault and no note beyond the two a
card with a monitor already gives. The banked program's pixel is the host float
reference's over 100 dependent steps (the model's value is 0.0015 of 255 from a
double-precision recurrence). Mesa's ``eglkms`` draws
and sets the mode, then waits for a character on its standard input before it
restores the console: a background run with its input at end of file shows the
console again after about 3 s, and held open with ``(sleep 900 | eglkms) &`` it
shows the same triangle on the R350 and the R420. That is what the model does
with that driver, not what a Prism does.

Whether the PROM reports TIOCA revision A, and a real R350's
capability offset, status and ROM are *unknown*. ``qemu-system-ia64`` logs what the driver touches that the
model leaves out under ``-d unimp,guest_errors``.

Legacy VGA text
---------------

The EFI shell's VGA console needs no mode set and no option ROM. It needs a
function of class ``0x030000`` with I/O and memory decode enabled and the card
already in colour text mode: 80 by 25, text memory at ``0xb8000`` and the CRTC
index and data ports at ``0x3d4`` and ``0x3d5`` (*software expectation*: the
EFI's VGA mini-port driver, chips ``software/firmware/snprom/efi-vga.md``).
The PROM, not the EFI, runs a VGA card's ROM when it has one. The model has
no ROM unless ``romfile`` names one, so function 0 resets already in that state: miscellaneous output
``0x67``, the sequencer, graphics controller and CRTC of mode 3, the CRTC
unlocked. Whether a real FireGL board reaches text mode without its ROM is
*unknown*; that it needs it is *inferred*. The register values are those of
the standard mode 3, an *approximation* for this card. Legacy ports and
memory reach the card through the TIOCA's I/O and legacy windows
(:ref:`sgi-tioca`). Linux sends only the VGA ports below 64 KiB (``0x3b0`` to
``0x3bb``, ``0x3c0`` to ``0x3df``) to the I/O window; ports from 64 KiB up use
the space number ``port >> 24`` (*software expectation*).

Linux takes its VGA console bases from the PROM's console table only for an
entry the EFI variable ``VGACons`` marks primary (*software expectation*). The
run below prints that the PROM selected the pipe by default, with no variable
set, so no guest needs to set it (in that model run, which shows what the model
does). The captured Prism has ``0017:00:00.0`` as its boot display too: it owns
the VGA ports in ``/proc/ioports`` (*inferred*).

.. _prism-graphics-rom:

With the card's own ROM
~~~~~~~~~~~~~~~~~~~~~~~

An image of a real card's ROM can be fitted with
``-device ati-r300,bus=tioca-pci,addr=0,product=x3,romfile=FILE``. SGI's differs
from the one on a FireGL X3 for a PC. With a dump of SGI's
(``ATOMBIOSBK-ATI VER009.104.001.213``) the PROMs of SAL 5.04 and 4.56 both run it
in their x86 emulator, reach ``Shell>`` and show the shell in the card's text
buffer (in a model run). It adds about a minute to the start. Linux then takes the
connectors from the ROM and reads the CRT's EDID on ``DVI-I-1`` (in a model run). On the way the PROM
reads I/O port ``0x14``, which no card claims (:ref:`sgi-tioca`).

With no ROM, SAL 4.56 prints ``ILLEGAL EXTENDED X86 OPCODE!`` once, as its
emulator runs into memory that holds no ROM, and goes on to show the shell on the
card all the same (in a model run). SAL 5.04 does not.

Model run
---------

The stock ``shub1snprom.bin`` (snprom 10.54, SAL 5.04), from reset on
``-machine prism`` with a pipe on each bus and the flash stores and
options of :ref:`prism-functional`, reaches the EFI shell. Its
console shows, among the usual lines, the two TIOCAs' buses in the topology
table, as it does with ``-vga none``::

      0x0017     0x00   GAbrick   001:02     03  001c02:slot0:slab1:corelet2:agp
      0x001b     0x00   GAbrick   001:02     03  001c02:slot0:slab2:corelet2:agp

and, only with a pipe fitted, the line::

    Default Kernel VGA console device selected: [0017:00:00.00]

The segments are the real Prism's (*inferred*). The PROM computes them from the
module, the slab and the L1's letter: with ``l`` in place of ``b`` the first bus
is ``0x0015`` and a ``DORADO`` (chips
``platforms/sn2/prism-pipe-enumeration.md``, *software expectation*). A trace of the TIOCA's configuration cycles shows the
PROM place BAR 0 at ``0x08000000``, BAR 1 at ``0x1000`` and BAR 2 at
``0x100000``, write ``0x7d006322`` to the AGP command register at
offset 8 of the capability, set command
``7`` on both functions, write the interrupt line, and size both functions'
expansion ROM BAR to 0. That is what the model did in one run; it shows
what the model does, not what a Prism does. The ``0x08000000`` matches the
2019 boot log's first BAR; that is the 128 MiB BAR 0 the first-fit pool gives
it, not a second source (*inferred*). The PROM printed no "Found AGP
capability" line on the console, so the AGP gate's own message is not shown;
the command write is what shows the gate passed.

At the ``Shell>`` prompt of that run, the card's text buffer, read through
the TIOCA's legacy window (``0xb8000`` into it, 80 columns by 25 rows of a
character byte and an attribute byte), held the EFI boot manager and shell
text, so the shell's console reaches the card's text window in a model run.
The characters of the 25 rows, with ``.`` for the two arrow glyphs, were::

    EFI Boot Manager ver 1.10 [14.62]

    Partition  0:                           Enabled Disabled
        CBricks          2         Nodes          3        0
        RBricks          0         CPUs           4        0
        IOBricks         2         Mem(GB)        4        0

    Please select a boot option

        EFI Shell [Built-in]
        Boot option maintenance menu


        Use . and . to change option(s). Use Enter to select an option
    Loading: EFI Shell [Built-in]
    EFI Shell version 1.10 [14.62]
    Device mapping table
    Shell>

The SAL lines the PROM printed before the boot manager are not in the
buffer. With ``vga-posted`` off, the same run printed the same "Default Kernel
VGA console device selected" line and ``Shell>`` on the serial console, and the
buffer stayed all zero, so the card's text mode is what the shell needs in
the model; why the shell writes nothing otherwise was not traced. The model
does not scan the text out: a QMP ``screendump`` in the run wrote an
all-black 640 by 480 image. The run did not boot an operating system.

.. _prism-graphics-linux:

Linux runs
----------

With an R420 on each bus, Linux 7.3.0-epic1-SN2 loaded ``sgi-agp`` and
``radeon``, which bound ``0017:00:00.0`` and ``001b:00:00.0``. Each reported "AGP
mode requested: 8", a 1024 MiB GTT at ``0x8000_0000`` and 128 MiB of video
memory, found its CRT and made a frame-buffer console, ``fb0`` and ``fb1`` (in a
model run). The interrupts of the two cards have a line each, as on the real one.

The T2 live image's Linux (``linux-sn2`` commit ``eb5ca12536d3``) booted on the
machine above, with its R350 pipe, to a shell with ``init=/bin/bash``, loaded
``sgi-agp`` and then ``radeon``, with no connector forced and ``init=/bin/bash``
the only addition to the image's kernel command line. In that model run the
probe ran to its end (the ring and indirect-buffer tests passed, with the
connector table of the generic R350), ``VGA-1`` read connected with the EDID of
:ref:`sgi-ati-r300-monitor`, ``DVI-I-1`` and ``SVIDEO-1`` read disconnected,
also after a forced detect, and ``/dev/fb0`` (``radeondrmfb``, 1024 by 768 at 32
bits) appeared about 25 seconds of guest time after the ``modprobe`` started. A
pattern written to it was in a QMP screendump of the card's first head, and the
log showed no register of the card left undefined but one the model stores and
notes (``0x180``). Neither the card's interrupt nor the bridge's error interrupt
fired. That is what the model does with the driver of that image, not what a
Prism does.

Model limits
------------

- The real card's writes of part of a cache line can stop a real TIO
  (:ref:`sgi-tioca`); the model takes them.
- No option ROM unless one is given (above). The AGP command register stores and does nothing: the
  card's DMA reaches memory through the TIOCA's GART whatever it holds, and no
  AGP transfer rate, sideband or fast-write behaviour is modelled.
- A processor reaches the pipe's BAR 0 and BAR 2 through the TIO's big
  windows once the translation entries the PROM writes are set: window 7 for
  PCI memory below 1 GiB in Linux's root bridge table, 6 and 5 above
  (:ref:`sgi-tio`). The widths the TIOCA passes to the card, what a load
  returns after a PCI abort and the PROM's shadow of the option ROM at
  ``0xc0000`` are *unknown* and not modelled.
- The register window has no configuration-space mirror, the VGA misc alias is
  not mapped, and the microcode is not executed (the table above).
- The CRT on the X3's first DVI-I connector is the model's choice. Each running head
  raises the card's vertical-blank interrupt once a frame while the driver has
  it enabled (:ref:`sgi-ati-r300-interrupts`), through the same INTA path as
  the software interrupt; no hot-plug interrupt is raised, and the other
  connectors have nothing attached.
- The R420's 4x multisample colour order and Hyper-Z tables are not modelled
  (:ref:`sgi-ati-r300-r420`). Power management keeps the state a guest writes
  and gates the BARs with it; a return to D0 does not reset the card.
- No text-mode scan-out: the card's console shows no text, so the shell's
  output is readable only from the text buffer.
- What the secondary function's BARs are for is *unknown*.

Tests
-----

``tests/qtest/sgi-prism-test.c`` reads the pipe's two functions through the
TIOCA's configuration window (the R420 by default, the R350 with a ``-device``):
IDs, classes, header type, subsystem, BARs, the capability list,
the AGP status the PROM gates on and a write of the PROM's command value, the
BAR 0 size, and the legacy text memory and CRTC ports. It also checks that a
machine started with ``-vga none`` reads all ones from both functions, that the pipe
is at the named bus and ``addr=0`` by default, and that a ``-device`` on that bus
takes the slot's facts and a wrong address, a product the slot refuses or a value
it does not offer is refused. Another fits a pipe on each bus, or only on the
second, and checks that their registers and interrupts are separate. A
third test programs the bridge as Linux's ``sgi-agp`` does, places a ring, an
indirect buffer and a GART table in node memory (a ring page on the second
node, which a table entry reaches by its NASID) and has the pipe's command
processor run them through the aperture, then raises the card's interrupt and
an invalid-entry error and checks each reaches its destination. A fourth
programs the card's memory-controller registers as ``radeon`` does and draws into
a surface in the aperture, one that straddles two 16 KiB table pages, and checks
that the pixels land in the node memory the table names, and that an invalid
entry drops them without stopping the machine (:ref:`sgi-ati-r300-gtt`).
Another programs the TIO's translation entries as the PROM does and reaches the
pipe's registers and frame buffer through big windows 7, 6 and 5 and through the
legacy windows, at the addresses Linux's firmware tables list.
``tests/functional/ia64/test_prism_prom.py`` (thorough) runs the PROM to
``Shell>`` with the pipe fitted and checks that the text buffer, read with
QMP ``memsave`` through the TIOCA's legacy window, holds a row ``Shell>``.
``tests/qtest/ati-r300-test.c`` covers the card options on the SGI PIC, and the
engine's cargo tests pin the registers ``radeon`` reads first and the DDC pad,
comparators and mode-set registers of :ref:`sgi-ati-r300-monitor`. The Prism
test also reads the pad on the real pipe.
