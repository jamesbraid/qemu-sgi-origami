.. SPDX-License-Identifier: BSD-3-Clause

.. _prism-graphics:

Prism graphics: one pipe behind a TIOCA
=======================================

The ``prism`` machine can fit one graphics pipe, an ATI R350 (FireGL X2) card
of two PCI functions, on the PCI bus of its TIOCA (:ref:`sgi-tioca`), so that
the stock PROM and Linux enumerate it. The pipe is the ``ati-r300`` device
and its identity-only second function, ``ati-r300-secondary``
(:ref:`sgi-ati-r300`), fitted with ``-machine prism,graphics-pipe=on``. The
machine and its flags are on :ref:`prism`. Only enumeration is modelled: the
bridge's AGP aperture and GART are not, and the card draws as far as
``ati-r300`` already does.

Facts are rated *established*, *observed*, *software expectation*,
*inferred*, *approximation* or *unknown*, as on the other SGI pages. No Prism
has been read and no capture of one is held, so nothing here is *observed* of
the hardware. What the PROM and Linux need is a *software expectation*.

Sources
-------

- chips ``platforms/sn2/prism-pipe-enumeration.md``,
  ``software/firmware/snprom/efi-vga.md``, ``devices/tioca/gart-and-agp.md``
  and ``platforms/sn2/prism-r420-vs-r350.md`` at ``93f6e28c``: the stock PROM
  (firmware registry entry ``firmware/snprom-10.54/shub1snprom.bin``, SAL
  5.04), the EFI it carries, and Linux's ``sgi-agp``, ``tioca_provider`` and
  ``radeon`` drivers, read for what a pipe must report. The page cites the
  PROM by image address.
- The PCI ID list snapshot of 2026-10-01 for the two card IDs.

Topology
--------

The pipe is the only device on the TIOCA's PCI bus. The TIOCA's configuration
window has no device-number field, so the pipe is device 0 and its two
functions are ``00.0`` and ``00.1`` (*software expectation*: PROM image
address ``0xffb7b520``). The PROM probes function 0 and goes on to functions 1
to 7 only when function 0's header type has bit 7 set (*software
expectation*), so function 0 is a multifunction device. Two functions is
*inferred* from the 2019 public boot log and the SGI guide's ``lspci`` sample,
which both show a second function. Which TIO corelet a real Prism's TIOCA uses
is *unknown*; the model uses corelet 2 (:ref:`prism-machine`), an
*approximation*.

Identity
--------

.. list-table::
   :header-rows: 1

   * - Field
     - Function 0
     - Function 1
     - Rating
   * - Vendor, device
     - ``1002:4e4b`` (R350 GL, FireGL X2)
     - ``1002:4e6b``
     - *established* (function 0, in the ID list), *inferred* (that a Prism
       board carries it), *inferred* (function 1: every listed pair of the
       family differs by ``0x20``)
   * - Class
     - ``0x030000``, VGA-compatible controller
     - ``0x038000``, display controller, other
     - *software expectation* (function 0: the PROM, the EFI's VGA driver and
       ``sgi-agp`` require exactly this), *inferred* (function 1 is a
       display-class function), *unknown* (its sub-class, which no code
       reads; ``0x038000`` is the conventional value)
   * - Header type
     - ``0x80``, multifunction
     - ``0x00``
     - *software expectation* (the PROM's probe needs bit 7)
   * - Revision, subsystem
     - ``0x00``, ``0000:0000``
     - same
     - *unknown*; the model's values are an *approximation*
   * - BAR 0
     - 128 MiB prefetchable memory
     - none
     - *inferred* (the 2019 log shows 128 MiB at ``0x08000000`` for one
       function and again at ``0x10000000`` for the other), *unknown* (the
       board's real size, and whether function 1 has the BAR)
   * - BAR 1, BAR 2
     - I/O, and the 64 KiB register window
     - none
     - *software expectation* (Linux ``radeon`` takes the first I/O resource
       and BAR 2), *unknown* (sizes)
   * - Expansion ROM
     - none
     - none
     - *unknown*

The model gives function 1 no BAR although the 2019 log shows a second 128 MiB
BAR: the log's second function may be the secondary's own frame-buffer
window, and that is *unknown*. The model's frame buffer is the 128 MiB of
the log, not the 256 MiB the card's default is (:ref:`sgi-ati-r300-identity`),
an *approximation*.

The PROM never tests vendor or device ID: it prints them and stores function
0's in its configuration record (*software expectation*). It sizes each BAR
and the expansion ROM from what the function reports, places them from
first-fit pools and writes ``7`` to the command register when they all fit
(*software expectation*). A function with no expansion ROM reads 0 from the
ROM BAR, which the PROM and the EFI take as "no ROM" (*software expectation*).
Whether the real boards carry a ROM, which SAL_B would run through its x86
emulator for a VGA function, is *unknown*.

.. _prism-graphics-agp:

The AGP capability
------------------

Function 0 carries a capability with ID 2, reachable from the capability
pointer at ``0x34``. The PROM tests for ID 2 and then reads the status dword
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
     - *software expectation*
   * - ``+4``
     - ``0x7d00022b``
     - status: 4x and 8x (bits 0 and 1), AGP 3.0 mode (bit 3), 64-bit
       addressing (bit 5), sideband addressing (bit 9), 126 requests
       (bits 31:24)
     - *software expectation* (bits 1 and 3, which the PROM tests, and bits 5
       and 9, which Linux reads next), *unknown* (every other bit and the
       request-queue depth, which the PROM does not read; the model's values
       are an *approximation*)
   * - ``+8``
     - ``0x00000000``
     - command, writable in the rate, fast-write, 4G, enable, sideband,
       calibration, request-size and queue-depth fields
     - *software expectation*

The PROM writes ``0x7d006322`` to the command register (*software expectation*:
``0xffb7b496``): queue depth 125, request size 3, sideband addressing, AGP
enable, 64-bit addressing and the 8x rate, with fast write clear. The model
stores the written fields and does nothing with them. Bit 17 of the status
(isochronous transfers) is clear, so the PROM does not write capability
offset ``0x20``. Which bits the real R350 reports is *unknown*.

The capability is the card's own: the TIOCA's GART, aperture registers and
error interrupt that ``agpmode=8`` needs in Linux (chips
``devices/tioca/gart-and-agp.md``) are not modelled. With the capability
present and AGP 8x reported, the PROM sets the TIOCA's calibration field from
status bits 12:10 and the Linux ``sgi-agp`` driver finds the class
``0x030000`` function with an AGP capability, as it needs to (*software
expectation*).

Legacy VGA text
---------------

The EFI shell's VGA console needs no mode set and no option ROM. It needs a
function of class ``0x030000`` with I/O and memory decode enabled and the card
already in colour text mode: 80 by 25, text memory at ``0xb8000`` and the CRTC
index and data ports at ``0x3d4`` and ``0x3d5`` (*software expectation*: the
EFI's VGA mini-port driver, chips ``software/firmware/snprom/efi-vga.md``).
The PROM, not the EFI, runs a VGA card's ROM when it has one. The model has
no ROM, so function 0 resets already in that state: miscellaneous output
``0x67``, the sequencer, graphics controller and CRTC of mode 3, the CRTC
unlocked. Whether a real FireGL board reaches text mode without its ROM is
*unknown*; that it needs it is *inferred*. The register values are those of
the standard mode 3, an *approximation* for this card. Legacy ports and
memory reach the card through the TIOCA's I/O and legacy windows
(:ref:`sgi-tioca`).

Linux takes its VGA console bases from the PROM's console table only for an
entry the EFI variable ``VGACons`` marks primary (*software expectation*). The
run below prints that the PROM selected the pipe by default, with no variable
set, so no guest needs to set it (in that model run, which shows what the model
does); whether a shipped PROM does the same with a real pipe is *unknown*.

Model run
---------

The stock ``shub1snprom.bin`` (snprom 10.54, SAL 5.04), from reset on
``-machine prism,l1-type-code.0=,l1-type-code.1=108,graphics-pipe=on`` with the
flash stores and options of :ref:`prism-functional`, reached the EFI shell
(in one model run). Its console shows, among the usual lines,
the TIOCA's bus in the topology table, as it does without the pipe::

      0x0015     0x00   DORADO    001:02     05  001c02:slot0:slab1:corelet2:agp

and, only with the pipe, the line::

    Default Kernel VGA console device selected: [0015:00:00.00]

The segment ``0x0015`` is 16 for the XG2N's module plus 5, the value the PROM
computes for slot letter ``l`` on slab 1 (chips ``platforms/sn2/prism-pipe-enumeration.md``,
*software expectation*). A trace of the TIOCA's configuration cycles shows the
PROM place BAR 0 at ``0x08000000``, BAR 1 at ``0x1000`` and BAR 2 at
``0x100000``, write ``0x7d006322`` to the AGP command register at
configuration offset ``0x48`` (the capability is at ``0x40``), set command
``7`` on both functions, write the interrupt line, and size both functions'
expansion ROM BAR to 0. That is what the model did in one run; it shows
what the model does, not what a Prism does. The ``0x08000000`` matches the
2019 boot log's first BAR; that is the 128 MiB BAR 0 the first-fit pool gives
it, not a second source (*inferred*). The PROM printed no "Found AGP
capability" line on the console, so the AGP gate's own message is not shown;
the command write is what shows the gate passed. The run did not boot an
operating system and the screen was not looked at, so that the shell's text
reaches the card's text window is not shown.

Model limits
------------

- One pipe. The guide's second pipe is not fitted (:ref:`prism`).
- No option ROM, no GART, no aperture and no AGP bus-master behaviour. The
  card's own AGP command register stores and does nothing.
- No R420 board (``1002:4a4d``). The R350 and R420 differ in pipe count, the
  microcode and the AGP path; the card models the R300 family only
  (chips ``platforms/sn2/prism-r420-vs-r350.md``).
- Subsystem IDs, revision, BAR sizes, the secondary's BARs and the status
  bits above are *unknown*.

Tests
-----

``tests/qtest/sgi-prism-test.c`` reads the pipe's two functions through the
TIOCA's configuration window: IDs, classes, header type, the capability list,
the AGP status the PROM gates on and a write of the PROM's command value, the
BAR 0 size, and the legacy text memory and CRTC ports. It also checks that a
machine without ``graphics-pipe=on`` reads all ones from both functions.
``tests/qtest/ati-r300-test.c`` covers the card options on the SGI PIC.
