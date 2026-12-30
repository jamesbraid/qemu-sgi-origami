.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-ati-r300:

=====================================================
ATI R300, R350 and R420: PCI graphics pipe functions
=====================================================

Used in :ref:`sgi-ip53` (the ``onyx4-g2`` topology of the Onyx4 host), where
the card is a graphics pipe, on the Prism (:ref:`prism-graphics`), and, opt-in
through a devices file, on a PC (tested on ``-machine pc``). The ATI R300
(FireGL X1), R350 (FireGL X2) and R420 (FireGL X3-256) are graphics chips on a
PCI card. QEMU models the card as the ``ati-r300`` PCI function in
``hw/display/ati-r300.c``, a shell around the Rust ``ati-r300`` engine
(``rust/ati-r300``), and its second function as ``ati-r300-secondary``, which has
no behaviour. The devices are plain PCI functions: they build into any target
that has PCI, given a build with the Rust GPU library (``HAVE_SGI_GPU``). The
Onyx4 pipes and the Prism's are the machines that use them; what is specific to
the Onyx4 is in :ref:`sgi-ati-r300-platform`.

.. seealso::

   - Platform pages: :ref:`sgi-ip53`.
   - Building the card for another target: :ref:`sgi-ati-r300-properties`.
   - Related parts: :doc:`pic`, :doc:`graphics`.

The model is a functional profile for the command stream a driver sends. Most
board-level facts come from AMD's public register guides, from the public Linux
and Mesa drivers and from hardware inventories posted by owners, so a fact is
often *inferred* or an *approximation*. Facts are rated
as described in :ref:`sgi-ratings`.

.. _sgi-ati-r300-sources:

Sources
=======

- AMD's *R3xx 3D Register Reference*, revision 1.0
  (:src:`amd-r3xx-3d-registers-1.0`), for the register fields of the setup,
  raster, texture, fog and colour units, and AMD's *R5xx Acceleration*,
  revision 1.5 (:src:`amd-r5xx-acceleration-1.5`), for the command
  processor, the reset sequences and the memory layouts. The R5xx guide
  describes a later part; a field it shares with the R3xx guide is used for
  both, and a field only it has is rated by that.
- Mainline Linux's ``r300_reg.h``
  (:src:`linux 40d89a92f1c7 drivers/gpu/drm/radeon/r300_reg.h`) and Mesa's
  gallium r300 driver
  (:src:`mesa 9bd461bc7717 src/gallium/drivers/r300/r300_state.c`) for the
  register encodings the drivers write, as software expectations, and Mesa
  7.11's classic r300 driver
  (:src:`mesa de8f22af2825 src/mesa/drivers/dri/r300/r300_state.c`).
- The facts rated *inferred* for a Prism's R420s and their ROM come from the
  unpublished 2026-11-01 capture of a Prism (chips ``platforms/sn2/prism.md``
  at ``87bcf9ec7``, "Read on a real Prism"). The public lspci listing and the
  2019 boot log keep *observed* where cited.
- voyager, the reverse-engineering notes on the R300 in the Onyx4
  (https://github.com/jamesbraid/voyager). The pages cited here read shipped
  IRIX binaries (the option ROM images, the :term:`PROM` images and the user-space
  OpenGL library), AMD's documents and the public drivers, and cite no IRIX
  source. What they say is a *software expectation* here, stated beside the
  PROM image address or Linux name where there is one. The commits cited are
  ``96b5248b6781e2f1761ac2e4b07f1da873026d4a``
  (https://github.com/jamesbraid/voyager/commit/96b5248b6781e2f1761ac2e4b07f1da873026d4a,
  :src:`voyager 96b5248b6781`: the option ROM's init and the opcodes and clip
  writes of the user-space stream), ``f84e9be44a5ef38490acf79407f3f0b54ab3fa9d``
  (https://github.com/jamesbraid/voyager/commit/f84e9be44a5ef38490acf79407f3f0b54ab3fa9d,
  :src:`voyager f84e9be44a5e`: the clip rectangles and scissor bias),
  ``06c1f0a01d7a4d5272b7ac20adae19b7b76c25e4``
  (https://github.com/jamesbraid/voyager/commit/06c1f0a01d7a4d5272b7ac20adae19b7b76c25e4,
  :src:`voyager 06c1f0a01d7a`: the clip rule and the way the driver submits
  rectangles) and ``473243514a5e1cde3f14cae1cf2e99dcde664df0``
  (https://github.com/jamesbraid/voyager/commit/473243514a5e1cde3f14cae1cf2e99dcde664df0,
  :src:`voyager 473243514a5e`: how the PROM brings up the card and where a G2
  attaches).

- voyager's page ``software/linux-sn2/r300-formats.md``
  (:src:`voyager 179be3ac software/linux-sn2/r300-formats.md`), a read of AMD's
  two register guides, Mesa 26.2.4's r300 driver and Linux's ``radeon`` for the
  colour, depth and texture formats the R300, R350 and R420 accept and what a
  write or a fetch does to each. It is a *software expectation* except where a
  row says the AMD guide states it. Its address vectors check the tiled layouts below.

- voyager's page ``software/linux-sn2/radeon-r350-probe-and-modeset.md``
  (:src:`voyager b4f5b41 software/linux-sn2/radeon-r350-probe-and-modeset.md`),
  a read of Linux ``linux-sn2`` commit ``eb5ca12536d3``'s ``radeon`` driver
  (``radeon_combios.c``, ``radeon_connectors.c``, ``radeon_i2c.c``,
  ``radeon_legacy_crtc.c``, ``radeon_legacy_encoders.c``) and of the
  ``i2c-algo-bit`` and ``drm`` helpers it uses, for the monitor sense, the DDC
  lines and the mode set that :ref:`sgi-ati-r300-monitor` models. It is a
  *software expectation*: public driver source, never a measurement of a chip.

- voyager's page ``software/linux-sn2/r420-delta.md``
  (:src:`voyager 61b710e software/linux-sn2/r420-delta.md`), a read of Linux
  mainline ``radeon`` (:src:`linux b3b75d4f18c4 drivers/gpu/drm/radeon/r420.c`)
  and Mesa 26.2.4's r300 driver
  (:src:`mesa 96cb43121031 src/gallium/drivers/r300/r300_fs.c`) for what an R420
  needs on top of an R350, with the two AMD guides above and a public Prism
  ``lspci`` listing and 2019 boot log for the board's identity. Nothing was run
  on an R420, so the page's R420 stream rows are the drivers' code applied to
  captured R350 streams: a *software expectation* in every case, and the model's
  R420 behaviour is checked against that and never against silicon.

The facts taken from IRIX binaries are rated *software expectation* and name
the page they come from. The registry has no entry for the IRIX OpenGL library
or the option ROM images, so no image address is cited for the facts read from
them; the notes above are the only locator.

.. _sgi-ati-r300-identity:

Identity and placement
======================

The model presents:

.. list-table::
   :header-rows: 1

   * - Field
     - ``product=x1`` (default)
     - ``product=x2``
     - ``product=x3``
     - Rating
   * - Vendor, device
     - ``1002:4e47``
     - ``1002:4e4b``
     - ``1002:4a4d``
     - *observed* (X1 and X3-256), *inferred* (X2)
   * - Class
     - ``0x0300``, VGA compatible display controller
     - same
     - same
     - *observed* (class 3; the X3-256's ``0300`` is in a public listing),
       *inferred* (the subclass byte: the stock :term:`PROM`
       prints "class 3 subclass 3" for this card too)
   * - Revision, subsystem
     - ``0x00``, ``0000:0000``
     - same
     - ``0x80``, ``1002:4a4d``
     - *approximation*; *inferred* (the X3-256's, on a Prism)
   * - Status, minimum grant
     - ``0x0000``, 0
     - same
     - ``0x02b0``, 8
     - *approximation*; *inferred* (the X3-256's, on a Prism)
   * - Power management
     - none
     - none
     - version 2 at ``0x50``: D1 and D2, no PME
     - *unknown* (X1 and X2); *inferred* (the X3-256's, on a Prism)
   * - Interrupt pin
     - INTA
     - INTA
     - INTA
     - *approximation*; *inferred* (X3-256)
   * - BAR 0
     - 128 MiB prefetchable memory, the frame buffer
     - 256 MiB
     - 256 MiB
     - *approximation* (X1), *observed* (X2), *approximation* (X3-256: the
       board has 256 MB, *established* by the Prism guide's text, but the BAR a
       Prism shows is 128 MiB, :ref:`prism-graphics-slot`)
   * - BAR 1
     - 256 bytes of I/O space
     - same
     - same
     - *approximation*; *inferred* (X3-256)
   * - BAR 2
     - 64 KiB memory, the register window
     - same
     - same
     - *inferred* (X1 and X2), *observed* (X3-256)
   * - Expansion ROM
     - the file named by ``romfile``, none by default
     - same
     - same
     - *approximation*; the X3-256 has a 128 KiB one (*observed*), which the model
       leaves out unless ``romfile`` names an image that posts the card

``vram-mib`` overrides the frame buffer size with a power of two from 16 to
1024; the Prism's slot gives its X2 and X3 128 MiB (:ref:`prism-graphics-slot`).
The roles of the BARs are *inferred* from the public driver's use of the chip
family and the register window's size from the engine's register file. The X1's and X2's
revision and subsystem identity and the X1's memory size are *unknown*; an
inventory line that gives them would settle them.

``ati-r300-secondary`` is the card's function 1: vendor ``1002``, device
``4e67``, class ``0x0380``, with no BAR. The inventories list it, so the model
presents it, *observed*; that IRIX leaves it unbound is *inferred* from the
absence of ``4e67`` from the driver's public ID table. It does nothing.

``ati-r300-secondary`` takes the same ``product`` and, for ``x2``, presents
``1002:4e6b``. Every listed pair of the family differs by ``0x20``, which makes
the R350's secondary ``4e6b`` (*inferred*; no source gives it). For ``x3`` it
presents ``1002:4a6d``, revision ``0x80`` and class ``0x0380``, all *observed*
in a public listing of a Prism's six pipes (the R420's pair differs by ``0x20``
too), and two BARs, a 128 MiB prefetchable memory BAR 0 and a 64 KiB memory
BAR 1, whose sizes a 2019 Prism boot log shows (*observed*). What they are for
is *unknown*, so each reads zero and ignores a store, logging the access under
``-d unimp``, an *approximation*.

``product=x3`` is the R420 of the FireGL X3-256 in a Prism's XG2N: the one
board a capture of a Prism shows. The Onyx4's slots do not offer it: the IRIX
driver and the Onyx4's documents name the X1 and X2 only, so an R420 there has
no software and no evidence (:ref:`sgi-sn-graphics-pipes`). It runs the same
engine as the other products with the differences of :ref:`sgi-ati-r300-r420`.

.. _sgi-ati-r300-properties:

Properties
==========

``product`` is ``x1``, ``x2`` or ``x3``. ``vram-mib`` sets the frame buffer size.

``agp=on`` gives function 0 an AGP capability (ID 2) at ``0x58``, the head of its
capability list: version 3.0, with status ``0xff00021b`` (4x and 8x, AGP 3.0
mode, fast writes, sideband addressing, 256 requests, 64-bit addressing
clear) and a command register
that stores the rate, fast-write, enable, sideband, calibration, request-size
and queue-depth fields and not the 64-bit one. The capability does nothing: no
bridge consults it and no AGP transfer is modelled. The Prism's PROM enables its
AGP path only when the status has bits 3 and 1 set
(:ref:`prism-graphics-agp`), a *software expectation*. Register ``0xf5c`` mirrors
the status dword. The offset, the status
and the command bit that does not stay are *inferred* on a Prism's two R420s;
the other products report the same, an *approximation*. It is off by default, which is the
Onyx4's card.

``vga-posted=on`` makes function 0 reset, and be reset, in colour text mode
3: miscellaneous output ``0x67``, the sequencer, graphics controller and CRTC
registers of the standard mode, the CRTC unlocked, the attribute controller's
palette with video enabled, the DAC's 64 colours and an 8 by 16 font in plane 2
(QEMU's own, not a board ROM's), and a blank screen, so the CRTC answers at ``0x3d4`` and ``0x3d5``
and a character cell written at ``0xb8000`` reads back and shows.
It stands in for the option ROM, which the model does not run, for firmware
whose text console needs the card already in that mode (:ref:`prism-graphics`),
a *software expectation*. Whether a real board is in text mode before its ROM
runs is *unknown*; the register values are the standard mode's, an
*approximation*. It is off by default: the card then resets to the VGA core's
all-zero state, and the option ROM sets the mode.

``secondary-function=on`` makes function 0 create its ``ati-r300-secondary`` at
function 1 of the same slot, with its ``product``, and show the multifunction bit,
which a ``-device`` pair would otherwise give. It is off by default: the Onyx4's
pipes name their secondary, when they have one, as a ``-device``. The Prism's
catalogue slot sets it (:ref:`prism-graphics-slot`).

``monitor=vga`` or ``monitor=dvi`` attaches a CRT to that connector's DDC pad
(:ref:`sgi-ati-r300-monitor`): the pad's pin levels follow an I2C slave that
serves an EDID, the DAC's load-detect comparator reads set, and the registers
Linux's mode set path touches that the definitions lack exist. It is off by
default: the card then keeps every behaviour of the Onyx4's, and the pads read
back what was stored. A FireGL X3 (``product=x3``) has only DVI-I connectors and
refuses ``monitor=vga``. The Prism's catalogue slot sets ``monitor=dvi`` on an X3
and ``monitor=vga`` on an X2 (:ref:`prism-graphics-slot`).

``x-gpu=on`` is refused at realize, with "the GPU pipeline is not complete; use
x-gpu=off". The GPU mode lands once, complete and exact, with no hybrid in
between, so there is no partial GPU path to ask for. ``x-gpu=off`` (the default)
runs every draw on the CPU. :ref:`sgi-ati-r300-gpu` states the contract of the
mode.

The device exists only in a QEMU built with ``--enable-rust`` and the Rust GPU
library, whose build needs ``bindgen`` and links every graphics engine
``rust/sgi-gpu`` carries, not only this one. SGI machines turn it on with their
board; any other target turns on ``CONFIG_ATI_R300=y`` in its devices file,
for example ``--with-devices-x86_64=ati-r300``
(``configs/devices/x86_64-softmmu/ati-r300.mak``). It also builds the head
scan-out and engine host code in ``hw/display/sgi/``, which the SGI graphics
heads share.

.. _sgi-ati-r300-registers:

Register window
===============

BAR 2 is the register window. Every 32-bit-aligned offset the register
definitions name is stored; the engine acts on the command processor, the
interrupt, the scan-out and the draw state, and stores the rest without effect.
Offsets the definitions do not name log ``LOG_UNIMP`` and read zero. A byte or
halfword store replaces its part of a register that holds what was written, as
the IRIX X module stores the clock and palette index registers, a *software
expectation*. A register whose write has an effect (interrupt status, the soft
resets, the stepping data ports, the apertures and the scratch write-backs)
takes whole words only, and any other width or alignment is noted and not taken.

The FireGL option ROM's init and mode set write more registers than the
definitions name (:src:`voyager 96b5248b6781 devices/rom/`, read from the shipped
ROM images, *software expectation*). The model stores each of them without
effect and notes once a write to an offset no source names (``0xec``, ``0x118``,
``0x168``, ``0x180``, ``0x184``, ``0x188``, ``0x18c``, ``0x2f4``, ``0x3e8``,
``0xaa0`` and ``0xd10``), *unknown*. Storing the named ones is an
*approximation*: a read gives back what was written, so a status bit never
changes. Linux's ``radeon_reg.h`` names status bits in ``I2C_CNTL_0`` (done,
nack, halt and go) and the pad inputs of ``GPIO_VGA_DDC`` and ``GPIO_DVI_DDC``;
a guest that polls them would wait forever, unless ``monitor`` gives the pads
a monitor to read (:ref:`sgi-ati-r300-monitor`). ``I2C_CNTL_1`` and ``I2C_DATA``
carry the I2C transfer and have no effect here. ``BUS_CNTL``, ``SEPROM_CNTL1``,
``TMDS_TRANSMITTER_CNTL``, ``TMDS_PLL_CNTL``, ``FCP_CNTL``, ``FLUSH_4`` and
``RB2D_DSTCACHE_MODE`` have no status bit named in the headers, *unknown* on a
real chip. The clock PLL and the memory controller each
hold 64 registers behind an index and a data port (``CLOCK_CNTL_INDEX`` and
``CLOCK_CNTL_DATA`` at ``0x8`` and ``0xc``, ``0x1f8`` and ``0x1fc``). A data
write reaches the register the index selects only when bit 7 of the PLL index
or bit 8 of the memory-controller index is set, and a read returns the selected
register (Linux ``radeon_reg.h``, *software expectation*). What those registers
mean is *unknown*; they only store, and are saved with the engine, the pixel
dividers also giving the console's refresh rate (:ref:`sgi-ati-r300-display`).
One exception is ``PPLL_REF_DIV`` and ``P2PLL_REF_DIV`` (PLL indexes 3 and ``0x2b``,
the two heads' pixel clocks): bit 15, the atomic-update flag, reads back clear.
Linux's ``radeon_pll_write_update`` sets it and
``radeon_pll_wait_for_read_update_complete`` polls until it clears (the second
head has the same pair), and the IRIX X module spins on it the same way for
index 3, a *software expectation*. The update applies at
once here, an *approximation*: the time a real chip takes is *unknown*.

Offset ``0x150`` reads ``0x1f``. Linux's ``radeon_reg.h`` gives it two names:
``MEM_STR_CNTL``, whose bits 3:0 are the power-up-complete bits ``PWRUP_COMPL_A``
to ``D`` (I read them as the four memory channels), and ``MC_STATUS``, whose
bit 2 is ``MC_IDLE`` and bit 4 ``R300_MC_IDLE``. The model has no
memory-controller latency, so everything reads done and idle. Linux's option
ROM interpreter waits for the power-up bits and for ``MC_IDLE`` before it goes on
(``radeon_combios.c``), the wait the FireGL ROM's memory-mode script makes
(:src:`voyager 96b5248b6781 devices/rom/init-sequence.md`), a *software
expectation*. Before this the register read zero and each of the ROM's five
waits polled about 32,000 to 65,000 times before it gave up. Whether a real
chip's bit 4 is set while bits 3:0 are, and what the bits do under load, is
*unknown*.

``CONFIG_MEMSIZE`` (``0xf8``) and ``CONFIG_APER_SIZE`` (``0x108``) read the size of
the board memory in bytes from reset (a guest write replaces them), 128 MB for the
FireGL X1: Linux's
radeonfb takes the video RAM size from the first (bits 28:0) and reported 0 MB
without it, and the aperture is the BAR (``radeon_reg.h`` and ``radeon_base.c``,
*software expectation* for how they are used, *inferred* for the values: a
chip reports its memory, and the model's BAR is all of it). ``CONFIG_CNTL``
(``0xe0``) reads zero, which gives chip revision A11 in its bits 19:16;
what a real card reports there, and its other bits, are *unknown*. The same
list stores, with no effect, the registers Linux radeon and radeonfb touch
that the definitions lack: ``GPIO_MONID`` and ``GPIO_CRT2_DDC`` (``0x68``,
``0x6c``), ``LVDS_GEN_CNTL`` and ``LVDS_PLL_CNTL`` (``0x2d0``, ``0x2d4``), all
from ``radeon_reg.h``, and ``TMDS_CRC`` (``0x2a0``, from radeonfb's ``radeon.h``;
``radeon_reg.h`` has no such name), so a read gives back what was written and a CRC or
status bit never changes (*approximation*), and the eight surfaces' lower bound,
upper bound and info words at ``0xb04`` plus ``0x10`` a surface, which the IRIX X
server sets for its buffers (:ref:`sgi-ati-r300-aperture`).
Byte and halfword stores to ``GEN_INT_CNTL`` and ``GEN_INT_STATUS`` stay
refused (a write effect, above); Linux reaches both with 32-bit stores.

Linux's ``radeon`` probe reads some of these registers before it writes any
(``r100_restore_sanity``, ``radeon_card_posted``, ``r300_mc_init`` and the AGP
step, Linux ``eb5ca12536d3``), and the model answers each as it needs, with no
option: ``CP_CSQ_CNTL``, ``CP_RB_CNTL`` and ``SCRATCH_UMSK`` reset to 0,
``CONFIG_MEMSIZE`` is non-zero from reset and after one, so a driver that finds
no option ROM counts the card posted, ``MEM_CNTL`` bits 1:0 read 0,
``MC_STATUS`` bit 4 reads set, ``RBBM_STATUS`` shows 64 free FIFO entries and
``GUI_ACTIVE`` clear when idle, and ``MC_FB_LOCATION``, ``MC_AGP_LOCATION`` and
``AGP_BASE`` read back what they were given, all *software expectation*. The
register window mirrors one word of configuration space: with ``agp=on``,
``0xf5c`` reads the capability's status, where ``radeon`` reads it. Without
it the model returns 0 for that read, and for the second AGP base's store at
``0x15c``, and notes both, an *approximation*; with ``monitor`` both are plain
storage. A byte access at ``0x3c2``, the VGA misc
alias that ``radeon`` reads and clears the VGA RAM enable through, is noted and
has no effect, an *approximation*; with ``monitor`` it is taken and stored,
which does not touch the VGA core. The
Prism page lists the whole probe (:ref:`prism-graphics-radeon`).

BAR 1 holds an index port at offset 0 and a data port at offset 4 into the
same window, and the first 256 registers directly at their own offsets from 8,
in bytes, halfwords or words, the three ways the option ROM reaches the chip
(:src:`voyager 96b5248b6781 devices/rom/init-sequence.md`, read from the shipped
ROM images) and Linux's radeon driver reaches registers through its I/O
resource, a *software expectation*. A narrow access to a port takes the bytes it
names.

.. _sgi-ati-r300-vga:

Legacy VGA
==========

The card answers the legacy VGA ports ``0x3b0`` to ``0x3df`` in PCI I/O space
and the aperture at ``0xa0000`` to ``0xbffff`` in PCI memory space, each only
while the command register enables I/O or memory, *inferred* from how a PCI
card's legacy decode behaves. The Bochs VBE ports of QEMU's VGA cards are not
present: no R300 has them. The registers and the aperture are QEMU's VGA core:
the sequencer, CRTC, graphics and attribute controllers and the DAC keep what
the ROM writes and the aperture reads back through them. The aperture is video
memory of its own, one megabyte, not a window onto the frame buffer of BAR 0:
no source says how the chip's two window registers (``0x38`` and ``0x3c``) bank
VGA memory into it, *unknown*.

``CRTC_EXT_DISP_EN``, bit 24 of ``CRTC_GEN_CNTL``, picks what the first head
shows. Linux's radeon mode set and IRIX's X module set it with their modes
(:src:`linux db2ddb871435 drivers/gpu/drm/radeon/radeon_legacy_crtc.c`;
:re:`voyager devices/crtc/README.md#pixel-formats-and-arithmetic
@30c5794386be; software expectation; software`), and the Onyx4 option ROMs'
text mode set turns the CRTC on (bit 25) with bit 24 clear
(:re:`voyager software/ucode/option-roms.md#text-mode-3-what-the-mode-set-writes-to-the-display-controller
@30c5794386be; software expectation; software`). So while bit 24 is clear the
head shows the VGA core's text or graphics mode, whatever bit 25 says, a
*software expectation*, and a core never set up shows black. The model resets
the bit clear; the chip's reset value is *unknown*. The second head is
unaffected. No AMD document held describes the R300's display block. The
picture is QEMU's VGA core's, without the chip's cursor or gamma, an
*approximation*. It reaches QEMU's console (``screendump``, VNC, a local
window) and a ``display-shm`` viewer, which is given the console surface while
the VGA core draws it.

A guest that loads the palette through the VGA DAC ports (the mask at ``0x3c6``,
an index at ``0x3c8`` and three values, shifted right by 2, at ``0x3c9``) treats
the VGA DAC as the only palette. That the chip shows what it
was given is the part no source gives. ``radeon_reg.h``
names ``DAC_CNTL`` bit 13 (``DAC_VGA_ADR_EN``) and nothing more. The model
copies the VGA palette into the chip's when that bit is set, taking 6-bit
components shifted left by 2 (``0x3f`` gives ``0xfc``, the top bits are not
replicated) or as 8-bit with ``DAC_8BIT_EN``, *inferred* and an *approximation*:
the shift and the width switch have no source, and the IP35 PROM's menu
background was banded without them. ``ati-r300-pci-test`` checks the width
switch (``0x12``, ``0x34`` and ``0x56`` show as ``0x48d058``, or as ``0x123456``
with ``DAC_8BIT_EN``) and ``ati-r300-test``'s ROM replay checks that ``0x2a``
shows as ``0xa8`` and ``0x3f`` as ``0xfc``. The copy runs from the console refresh, so a run with no
display never loads the VGA palette into the chip, and it leaves the guest's
palette index alone. A migrated card keeps its chip palette.

.. _sgi-ati-r300-monitor:

Monitor and mode set
====================

With ``monitor=vga`` or ``monitor=dvi`` the card shows a CRT on that connector
and takes what Linux's ``radeon`` needs to find it and set a mode with no option
ROM. Each item is a *software expectation* of the driver (the voyager page and
the Linux commit in :ref:`sgi-ati-r300-sources`); what a real R300 or R350
returns is *unknown*, since no capture is held. Nothing here changes a card
without ``monitor``.

With no ROM, ``radeon`` builds its connector table from a generic one: on an
R350 a DVI-I connector (``DVI-I-1``, a TMDS encoder and the TV DAC, DDC on
``GPIO_DVI_DDC``), a VGA connector (``VGA-1``, the primary DAC, DDC on
``GPIO_VGA_DDC``) and an S-video connector (``SVIDEO-1``, the TV DAC, no DDC).
A ROM replaces that table. SGI's for the FireGL X3 lists two DVI-I connectors,
the first on ``GPIO_DVI_DDC`` and the primary DAC, the second on ``GPIO_MONID``
(``0x68``) and the second DAC, and an S-video one (*inferred* in Linux's list from
a dump of the ROM; the board itself has no S-video connector). So on an X3
``monitor=dvi`` is the first DVI-I connector, and with a ROM fitted the comparator
that reads set is the primary DAC's. With none it stays the second DAC's, where the
generic table has the DVI-I connector: on the primary DAC, Linux finds the one CRT
on ``VGA-1`` as well (in a model run). That is the model's choice, as a real X3
always has its ROM. The driver
decides ``VGA-1`` is connected when an I2C read at address ``0x50`` is
acknowledged and at least 6 of the first 8 bytes read are the EDID header
``00 ff ff ff ff ff ff 00``; an invalid EDID after that still leaves it
connected, with default modes. A hot-plug pin exists only on the DVI connector
and is not read by a polled detect on this chip.

That generic table is not the FireGL X3-256's. The model shows it anyway, an
*approximation*: it has a ``VGA-1`` that the board does not have, an
``SVIDEO-1``, and no ``DVI-I-2``. The board's connectors are these; Linux
builds them only from an AtomBIOS. The ``DVI-I-1`` and ``DVI-I-2`` DAC and DDC
rows rest on voyager's reading of the ROM's connector table, since the page
names no ROM image or address for them.

.. list-table::
   :header-rows: 1

   * - Fact
     - Rating
   * - Two DVI-I connectors
     - *established* (the Prism user's guide, 007-4701-002, Figure 1-1 and
       printed p. 145)
   * - ``DVI-I-1`` (CRT1 and DFP1): the primary DAC, DDC on ``GPIO_DVI_DDC``
       (``0x64``)
     - :re:`voyager software/linux-sn2/r420-delta.md#96-the-video-rom-and-its-connector-table
       @e78d84480bbe; software expectation; software`
   * - ``DVI-I-2`` (CRT2 and DFP2): the TV DAC, DDC on ``GPIO_MONID``
       (``0x68``), a pad the model gives no monitor
     - :re:`voyager software/linux-sn2/r420-delta.md#96-the-video-rom-and-its-connector-table
       @e78d84480bbe; software expectation; software`
   * - ``DVI-I-1`` uses the internal TMDS encoder and ``HPD1``, ``DVI-I-2``
       the external one and ``HPD2``
     - *inferred* from the device numbers
   * - Channel 1 is the left DVI-I connector
     - *established* (the Prism user's guide, 007-4701-002, printed p. 145)
   * - ``DVI-I-1`` is channel 1
     - *inferred*

A ROM of the board's own, supplied by the user with ``romfile``
(:ref:`sgi-ati-r300-rom`), gives Linux this connector table in place of the
generic one, a *software expectation*; ``monitor=dvi`` then puts the CRT on
``DVI-I-1``'s DDC pad. No guest has been run with such a ROM, so whether the
model satisfies what the ROM's own code asks of the card is *unknown*.

DDC pads
--------

``GPIO_VGA_DDC`` (``0x60``) and ``GPIO_DVI_DDC`` (``0x64``) each carry two
lines, data (SDA) and clock (SCL), in four fields: the output value A (bits 0
and 1), the pin level Y (8 and 9), the output enable EN (16 and 17) and a mask
(24 and 25). The driver sets a line low by setting EN with A clear and releases
it by clearing EN, and reads the line from Y. The pin is the open-drain
wired AND of the host and the slave, so Y is not a stored bit: it reads high
when neither pulls the line low, and the driver's ``sclhi`` fails after 2.2 ms
when SCL does not read high after it is released. A write to Y is ignored. The
mask is not consulted, an *approximation*: no source says what it gates.
``DVI_I2C_CNTL_0`` (``0x2e0``), which the driver also writes before a transfer,
stores and does nothing.

The slave is a 128-byte EEPROM at 7-bit address ``0x50`` that answers a write of
one byte, which sets its read pointer, and a read from there on, the pointer
stepping on and wrapping, and that never stretches the clock. Any other address
is not acknowledged. A transfer in flight when the card is reset or its state
loaded fails and the driver retries it. The EEPROM's size beyond one block, the
segment pointer at ``0x30`` and any timing are not modelled, *approximation*.

The EDID is one analog 1.3 block with a single 1024 by 768 at 60 Hz detailed
timing (65 MHz, negative sync), the name "TEST CRT" and a valid checksum; a test
sums it. The driver's checks (header, version 1, checksum, one detailed timing
at ``0x36`` with the active size at least 64 and non-zero sync widths, an analog
input and a pixel clock of at most 350 MHz) were read from ``drm_edid.c`` and
the block was built to meet them, so it is *inferred*: it has not been run
through a kernel in this page's source. Which monitor, if any, a real Prism
shows is *unknown*.

Load detect
-----------

The driver falls back to the DAC's comparator when a forced detect finds no
EDID. The primary DAC's output is ``DAC_CNTL`` (``0x58``) bit 7, read two
milliseconds after the driver sets bit 3; the TV DAC's is ``DAC_CNTL2``
(``0x7c``) bit 10, read ten milliseconds after bit 7 is set, and, for S-video,
``TV_DAC_CNTL`` (``0x88c``) bits 30 and 31. With ``monitor=vga``, and
with ``monitor=dvi`` on an X3 that has a ROM, bit 7 reads set while bit 3 is set, and with
``monitor=dvi`` otherwise ``DAC_CNTL2`` bit 10 reads set
while bit 7 is; the other comparators read zero (the TV and S-video outputs have
no load). The delays are not modelled: the bit reads set at once. What a real
comparator reads, with and without a CRT, is *unknown*. The status bits are not
stored: a write to them is dropped.

Registers of the mode set
-------------------------

These exist only with ``monitor`` and are stored with no effect except as the
last rows say. The driver reaches the first two for every cursor hide and show;
the rest are the writes of a mode set and of start-up that the definitions lack
(*software expectation* for the use, *unknown* for what a real chip does).

.. list-table::
   :header-rows: 1

   * - Offset, name
     - Model
   * - ``0x0`` ``MM_INDEX``, ``0x4`` ``MM_DATA``
     - ``MM_DATA`` reads and writes the register ``MM_INDEX`` names (any
       offset below 64 KiB except these two). The driver writes ``0x50``
       (``CRTC_GEN_CNTL``) to hide the cursor. An index with bit 31, the form
       for board memory through the window, or above 64 KiB reaches nothing and
       is noted
   * - ``0xb8`` ``PALETTE_30_DATA``
     - 256 writes at every CRTC enable. A 10-bit-a-component word (red 29:20,
       green 19:10, blue 9:0) loads the palette entry the index names, from the
       top 8 bits of each, and steps the index like ``PALETTE_DATA``, which
       shares it, an *approximation*: whether the two ports share a table is
       *unknown*. The palette does not change a 24-bit picture
   * - ``0x278`` ``FP_HORZ_VERT_ACTIVE``
     - written by every mode set of a CRT; stored
   * - ``0x130`` ``HOST_PATH_CNTL``, ``0x170c`` ``R300_DST_PIPE_CONFIG``
     - saved or ORed at start-up; they read back what was written. Bit 27 of
       the first (invalidate the read buffer) and bit 31 of the second (pipe
       auto-configuration) do nothing
   * - ``0x15c`` ``AGP_BASE_2``, ``0xf5c`` ``AGP_STATUS``
     - stored; the driver ORs bit 3 into the second and any value works. With
       ``agp=on`` the second reads the capability's status instead, and a store
       to it is kept but never read back, an *approximation*

Scan-out
--------

The picture Linux sets is the one :ref:`sgi-ati-r300-display` already shows:
``CRTC_GEN_CNTL`` bit 25 and the format in bits 11:8 (4 for 16 bits, 6 for 32),
``CRTC_H_TOTAL_DISP`` and ``CRTC_V_TOTAL_DISP`` for the size, ``CRTC_PITCH`` in
units of 8 pixels (the driver writes it into both halves of the register),
``DISPLAY_BASE_ADDR`` plus ``CRTC_OFFSET`` and ``MC_FB_LOCATION``. A linear
surface sets none of the tile bits. The pixel clock is read only for the
console's refresh rate: the PLL writes store, the atomic-update flag reads clear
(as above) and the picture never waits on a lock.
A running head raises a vertical-blank interrupt once a frame while the driver
has it enabled (:ref:`sgi-ati-r300-interrupts`), so a wait for one, or a page
flip, completes; mode set, the frame-buffer console and fences do not wait for
it.

.. _sgi-ati-r300-cp:

Command processor
=================

The engine pulls packets from a ring or indirect buffers in host memory
through the bus address space the card masters (on an SGI machine,
:ref:`sgi-pic-dma`): type 0 register writes
(including bursts), type 2 filler and type 3 opcodes, with write-back of the
read pointer and the scratch registers, a wait-until-idle and the software
interrupt, after the R5xx guide's command-processor chapter
(:src:`amd-r5xx-acceleration-1.5`), *inferred* for the R300. The ring's byte
swap field takes all four codes.

A stream that reaches no memory (a fetch that master-aborts, or a packet longer
than the ring) stops for good. The engine answers ``Idle::Stopped`` and notes
why; it is not a device fault, every register still works, and a CP soft reset
(``RBBM_SOFT_RESET`` bit 0, part of the R5xx guide's reset sequence) or a device
reset restarts it. No source says what the chip does after a master abort, so
the stop is an *approximation*. The model never raises PCI error status for
the fetch (on an SGI machine, as :ref:`sgi-pic-limits` says).

A write to ``GA_SOFT_RESET`` of ``0x100`` or more resets the 3D blocks behind the
setup engine: the vertex, rasteriser, scan converter, texture, fragment,
fog, colour and depth units lose their state, the vertex program memory
empties, the vertex array pointers and the draw in flight are dropped, and the
setup registers and ``GB_TILE_CONFIG`` stay (:src:`amd-r5xx-acceleration-1.5 10.2.1`), *software expectation*. A guest read of a cleared register still gives
the value it held, because the guide says shadow values are not reset, an
*approximation* since the guide names no shadowed register but the tile
configuration. A count below ``0x100`` is noted and ignored, *inferred* from the
guide's two sequences.

A CP soft reset (``RBBM_SOFT_RESET`` bit 0) also drops the draw in flight: the
pixels already drawn stay and the rest of the draw is lost. No source says
whether the chip drops it or finishes it, so this is an *approximation*
(``a_cp_soft_reset_drops_the_draw_in_flight_and_the_rest_of_it`` in the
engine's tests).

The type 3 opcodes the IRIX R300 driver emits
(:src:`voyager 96b5248b6781 software/model-contract/r300-stream-pm4-packets.md`,
read from its shipped library, *software expectation*) are ``NOP``, ``SET_SCISSORS``,
``WAIT_FOR_IDLE``, the three draw packets and their second forms, the vertex
array pointers, ``INDX_BUFFER`` and the three clears of the depth and colour
masks. The draws, ``INDX_BUFFER`` and ``LOAD_VBPNTR`` run as described below;
the three clears are noted and have no effect because no Hyper-Z or colour
compression state is modelled, and a clear shorter than the three dwords the
driver sends is refused; that minimum rests on the driver's packets alone, a
*software expectation*. Four opcodes carry data in a layout the notes
give (``0x1b``, a blit rectangle of three dwords; ``0x2b`` and ``0x2d``, six or
three dwords per immediate-mode vertex; ``0x30``) but no public source gives
their meaning, so each is refused with a note naming the layout, *unknown*, and
the stream goes on past it. The immediate-mode paths that use ``0x2b`` and
``0x2d`` and the blit path that uses ``0x1b`` therefore draw nothing.

.. _sgi-ati-r300-clip:

Clip rectangles, rule and scissors
==================================

``SC_CLIP_RULE`` and the four clip rectangles ``SC_CLIPRECT_TL_0`` to
``SC_CLIPRECT_BR_3`` decide which pixels a draw may store: the four
rectangle-inside flags of a pixel form a 4-bit number, and the bit of the
16-bit rule it selects says whether the pixel shows
(:src:`amd-r3xx-3d-registers-1.0 SC_CLIP_RULE`), *established*. The rule
resets to ``0``, which hides every pixel. A coordinate carries a bias of
1440 on both axes with no flip, and an edge is inclusive: the IRIX R300
driver writes ``(x0 | y0 << 13) + 0x00b405a0`` for the top left and
``((x1 - 1) | (y1 - 1) << 13) + 0x00b405a0`` for the bottom right of a
rectangle with an exclusive end, a *software expectation*; Linux and Mesa add
the same 1440 on the R300, also a *software expectation*. Per submit the driver writes
the rule ``0xfffe`` (a pixel shows if any rectangle holds it), then the four
rectangle pairs of each batch of four and the draw, so a list of five
rectangles draws twice; a batch of one to three repeats its last rectangle; an
empty list draws the one pixel at the origin; a negative count writes the rule
``0xffff`` and no rectangle; and the rule goes back to ``0xffff`` at the end,
all *software expectation*. The model keeps the rule and the rectangles as registers, so
each of these is the register traffic's own result. A draw whose every
fragment the rule and rectangles hide is noted once.

``SC_SCISSOR0`` and ``SC_SCISSOR1`` take the same packed fields with the same bias.
The IRIX R300 driver adds 1440 or 1088 to the scissor by a word of its own
record, which it sets to the subpixel denominator, 12 when ``GB_TILE_CONFIG``
bit 16 is clear and 16 when set, and it clears that bit in the copy it reads, so on
an R300 or R350 the bias is 1440
(:src:`voyager f84e9be44a5e software/model-contract/r300-stream-clip-scissor.md`
and :src:`voyager 96b5248b6781 software/model-contract/r300-stream-clip-scissor.md`
section 4, read from its shipped library, *software expectation*); Linux and Mesa add the same 1440.
The model takes no other bias, so the card has no property for it.
A scissor pair of zero is off. The ``SET_SCISSORS`` packet carries
fields (x in bits 13:0, y in bits 29:16) at the places of the 2D engine's
clip words, not of the 3D scissor, so the model keeps its two words as the 2D
clip and applies them to no 3D draw, *inferred*; the only values the IRIX driver
sends, ``0`` and ``0x1fff1fff``, leave that clip open.

.. _sgi-ati-r300-interrupts:

Interrupts
==========

``GEN_INT_STATUS`` and ``GEN_INT_CNTL`` raise the card's INTA line while
their masked intersection is non-zero. The software interrupt fires from a
write of ``GEN_INT_STATUS`` bit 26 and shows as bit 25
(:src:`linux 40d89a92f1c7 drivers/gpu/drm/radeon/r300_reg.h`), a *software
expectation*. The enable is ``GEN_INT_CNTL`` bit 25 and the acknowledge is a
write of bit 25 to ``GEN_INT_STATUS``. That is the whole sequence of the Onyx4
diagnostics' interrupt test (fire, wait for at least one interrupt, acknowledge,
then none may arrive, and none after the enable is cleared;
:src:`voyager a31c7fd software/diagnostics/olsg-sync-tests.md`), a
*software expectation*; the fire shows at the next pump, not at the write.

The vertical-blank sources are bit 0 for head 1 and bit 9 for head 2 in both
registers (Linux's names for them are the vertical-blank enable and status
bits; :src:`voyager 3f9e7b23 software/linux-sn2/r300-interrupts.md`), a
*software expectation*, as is the layout of the whole pair: no guide for the
R300 or R420 defines them. (The M56 register reference, RRG-216M56-03oOEM,
defines registers of the same names with a different layout, for a later
generation of chip.) A running head (``CRTC_GEN_CNTL`` bit 25, or its
head 2 form) raises its bit in ``GEN_INT_STATUS`` at the first blank line of
each frame, the moment ``CRTC_STATUS`` bit 0 rises, and the line stays up
while the status and the enable intersect. The status clears on a write of
1, the acknowledge Linux makes by writing back what it read. The enable that
counts is the one in force when the event happens. Linux's wait for a vertical
blank ends only when the head's frame counter has also moved, so the counter
(``CRTC_CRNT_FRAME`` at ``0x214``, ``CRTC2_CRNT_FRAME`` at ``0x314``) counts
frames of 60 Hz from device time while the head runs, 21 bits wide, and reads
zero while it is stopped (the same convention as the line registers). Linux
adds one to the count from the first blank line to the end of the frame, so the
counter steps where the frame wraps, not at the first blank line.

.. list-table::
   :header-rows: 1

   * - Fact
     - Rating
   * - Bits 0 and 9 of both registers, write-1-to-clear status
     - software expectation (Linux)
   * - ``CRTC_CRNT_FRAME`` is what Linux reads as the vertical-blank count
     - software expectation (Linux)
   * - The event at the first blank line, the counter stepping at the frame
       wrap
     - inferred, from the count Linux builds (it adds one from the first blank
       line to the frame's end) and from the line registers it reads with it
   * - INTA is the level of status AND enable
     - inferred: no public text states it for these chips
   * - An event with its enable clear sets nothing
     - approximation: whether the hardware latches a masked event is unknown
       (Linux's disable path reads and acknowledges status, which is
       consistent with either, and the M56 reference's remark that status
       "can be polled and acknowledged even if interrupts are disabled" is a
       datapoint from a different chip that does not transfer); the model
       keeps no timer for a head nobody asked an interrupt of
   * - A frame of exactly 60 Hz, phase from device time, not the enable
     - approximation, as the head timing registers below
   * - The counter reads zero while the head is stopped; the status survives
       a stop
     - approximation: no source says what the counter does

A hot-plug event (bits 4 and 10) is not raised: nothing in the model changes the
monitor at run time, and the VGA connector is polled by the driver. Bits 1 to 3,
5 to 8, 11 to 24 and 27 to 31 never set and store nothing. Bit 19 (graphics
idle) is defined and unused by Linux, so it never sets either.

.. _sgi-ati-r300-draw:

Draw path
=========

The engine runs the vertex and fragment programs in integer soft-float
(fp32 vertex, fp24 fragment), which the GPU pipeline's kernels reproduce word
for word;
each draw is rasterised in slices of 32,768 fragments so a large one does not
hold the machine. The rasteriser, texture unit, blender, stencil and depth
tests, clipping and the colour and depth buffers are the engine's own
fixed definitions, an *approximation* throughout: no source gives the chip's
subpixel precision, tie rule or interpolation. The engine draws triangle lists,
fans and strips, quad lists, quad strips (cut in GL order, an *approximation*),
polygons, points and lines (as the rectangle or parallelogram they cover), with
2D textures in the formats of :ref:`sgi-ati-r300-tex-formats`, bilinear and point filtering, mipmaps, the alpha
test, blending, stencil, clip rectangles and the scissors (:ref:`sgi-ati-r300-clip`), on
linear and tiled surfaces (:ref:`sgi-ati-r300-tiled-3d`).

A line's half width is ``GA_LINE_CNTL`` ``WIDTH``, in subpixels, and its
``END_TYPE`` shapes the ends: 2 is square (horizontal or vertical by the slope)
and 3 computed (perpendicular to the slope)
(:src:`amd-r3xx-3d-registers-1.0 pp. 20-21`), *established*. The model refuses
``END_TYPE`` 0 (horizontal) and 1 (vertical), and lines with texture stuffing:
the draw is dropped with a "R300: draw refused:" note.

Rounding the corners is the model's own, an *approximation*. A computed end is
offset by ``h (-dy, dx) / sqrt(dx^2 + dy^2)``, each component rounded to the
nearest sixteenth of a pixel, halves away from zero, in integers, and the
resulting quad is filled as two triangles under the triangle edge rule. No
source says how a chip rounds, so pixels along a line's edges may differ from
hardware; a chip's readback of a thin diagonal line would settle it. The ``f64``
evaluation this replaced gave the same words on every case compared: a grid of
small and coordinate-limit directions and 200,000 seeded ones at five half
widths (``the_integer_line_offset_matches_the_f64_one``). The back ends are
compared by ``a_resident_engine_draws_lines_as_the_cpu_engine_does``.

Anything else a draw reads is refused by name with a note, and the draw is
dropped: fixed-function fog (neither guide gives its equations; fog done in the
fragment program works), alpha to mask, Hyper-Z, multisampling, dithering,
byte-swapped buffers, user clip planes, line texture stuffing, the wFlags
triangle and cube, volume and compressed textures. The engine does not invent behaviour for them.

The mipmap level of detail is the GL one, from the texture coordinate one pixel
across and one down; the guides give no formula, so it is an *approximation*,
and Mesa's driver adds a small bias correction that says the chip runs slightly
low against it.

.. _sgi-ati-r300-points:

Points and point sprites
========================

The engine fills a point as the axis-aligned rectangle its size gives, centred
on its vertex, in one pass; it is not cut into triangles. Mesa's gallium r300
driver issues three kinds of point: the clear of a whole buffer (one point as
large as the buffer), the readback of a tiled buffer (one textured point per
region, a point sprite that copies a rectangle) and GL points and point sprites
whose size comes from the vertex program. Sources: AMD's R3xx and R5xx guides,
Mesa 26.2.4 (:src:`mesa 96cb43121031 src/gallium/drivers/r300/r300_state.c`),
Linux ``eb5ca12536d3`` and the shipped Onyx4 IRIX GL driver (image sha256
``f3342b4598e524338af90dcc208f08f93423ed3c49f19e47feb2bf40c625ef2e``), read in
:src:`voyager bbda6449 software/linux-sn2/r300-points.md`. The guest dumps are
the command buffers Mesa sent in run ``linux-20261210T213625-6f0a18``. Nothing
here is a measurement of a chip.

Size
----

``GA_POINT_SIZE`` (``0x421c``) holds the half width in bits 31:16 and the half
height in bits 15:0, 16 bits each, in subsamples: 1/12 pixel when
``GB_TILE_CONFIG`` bit 16 is clear and 1/16 when set
(:src:`amd-r3xx-3d-registers-1.0 pp. 22, 30-31`), *established*. Linux never
sets the bit, and Mesa and the IRIX driver both write
``trunc(size * 6)``, a *software expectation* that the unit is 1/12; the IRIX
packet builder puts the width in the high half (the shipped Onyx4 IRIX GL
driver, image sha256 ``f3342b45...`` at ``0x7b109c`` to ``0x7b10e8``). Voyager's
earlier page had the halves the other way round and was corrected. Mesa's
values decode exactly (the decode *established*, the values a *software
expectation* seen in the command buffers of a model run): ``0x18001200`` is 1024
by 768 pixels, ``0x01800180`` is 64 by 64, ``0x018000c0`` is 64 by 32 and
``0x00060006`` is one pixel.

A size of 0 gives a rectangle with no area, which covers no pixel, *inferred*.
A plain GL point is clamped to one pixel by ``GA_POINT_MINMAX``, a Mesa
setting; the model has no minimum of its own.

The engine works on a 1/16 pixel grid. A whole or half pixel size at a whole
or half pixel position is exact; another value is rounded to the nearest
sixteenth and can differ from the chip's twelfths by up to 1/32 pixel, an
*approximation*. It matters only when an edge lands that close to a pixel
centre: a one-pixel point at x = 9.96 is the pixel 10 on a 1/12 grid (the
position rounds to 10.0) and the pixel 9 here (it rounds to 9.9375).

Which pixels a point covers
---------------------------

A pixel is covered when its centre lies inside the rectangle: ``GB_MSPOS0`` and
``GB_MSPOS1`` (``0x66666666``, ``0x06666666``, Mesa's values) put every sample
at the pixel centre, decode *established* and values a *software expectation*
(:src:`amd-r3xx-3d-registers-1.0 p. 28`). A centre exactly on an edge follows
``SC_EDGERULE.ER_POINT``. Mesa writes the register as ``0x2da49525`` for every
primitive, so ``ER_POINT`` is 9, which AMD's table reads "left out, right in,
top in, bottom out" (:src:`amd-r3xx-3d-registers-1.0 pp. 36-38`): a centre on
the left edge is not covered, on the right edge it is, on the top edge it is and
on the bottom edge it is not. The decode is *established* and the value a
*software expectation*. AMD's prose for the field says bit 0 makes a sample
on a bottom edge count as inside, which contradicts its own table; the table is
used, because with it ``ER_TRI`` 5 reads as the usual top-left triangle rule.
Which edge is the top of a point is *unknown*: the engine takes the smaller
window y. The engine does not read ``SC_EDGERULE``; every point uses 9.

So with the vertex on a pixel centre an odd whole pixel size has no ties and
covers that many pixels centred on it, and an even size has its edges on
centres and covers ``c - n/2 + 1`` to ``c + n/2`` across and ``c - n/2`` to
``c + n/2 - 1`` down; with the vertex on a pixel corner it is the other way
round. This is *inferred* from the two rules above. The point's depth is its
vertex z over the whole rectangle, with no slope, and its colours are the
vertex's own; the clip rectangles, their rule and the scissor cut it as they
cut a triangle. The model gives a point and a round-end line the facing that the
``FRONT_FACE`` bit names; a square-end line takes the facing of its quad's
winding. Both are an *approximation*: AMD's R5xx note says points and
lines from a polygon-mode triangle are always front-facing, and it names the
R4xx and R5xx only, so whether the R300 and R350 share the limit is *unknown*
(:re:`voyager devices/ga/README.md#errata-and-driver-workarounds
@2c6e2008f01d; unknown; spec page`).

Clipping and the guard band
---------------------------

A clear or a blit writes ``VAP_CLIP_CNTL`` ``0x10000`` (``CLIP_DISABLE``) and
``VAP_VTE_CNTL`` ``0x300`` (window coordinates), so nothing is clipped; this is a
*software expectation* (Mesa 26.2.4, seen in a model run). A draw with the
clipper on keeps a point by its depth and by the guard band, not by its centre:
Mesa sets ``VAP_GB_HORZ_DISC_ADJ`` and ``VAP_GB_VERT_DISC_ADJ`` (``0x222c``,
``0x2224``) to ``1 + distance / (2 * scale)``, so a point whose centre is
outside the viewport by less than half its largest size is kept (*software
expectation*, Mesa 26.2.4 ``r300_state.c``), and the rectangle then shows as
much of itself as the scissor leaves. The engine drops a point whose centre is
behind the eye or outside the depth range, and, when the adjust registers have
been written, one whose centre has ``|x|`` or ``|y|`` above the adjust times
``w`` (that the discard test has this form is *inferred*). With the registers at
zero it applies no horizontal or vertical test. A point whose centre is beyond
the range setup holds is dropped with a note, as a triangle is.

The size from the vertex
------------------------

When ``VAP_OUT_VTX_FMT_0`` bit 16 is set the size comes from the vertex program
instead: the first channel of the output register after the position (slot 1,
channel X), in pixels, square, and ``GA_POINT_SIZE`` is not used. The half size
is clamped to ``GA_POINT_MINMAX`` (``0x4230``), the smallest in bits 15:0 and
the largest in bits 31:16, in the same subsamples. With the bit clear
``GA_POINT_SIZE`` rules and ``GA_POINT_MINMAX`` is ignored (every clear and blit
in the dumps has it at 0 and a large size). The bit and the clamp are
*established* for R5xx (:src:`amd-r5xx-acceleration-1.5 p. 142`) and *inferred* for R3xx;
Mesa programs the clamp as ``trunc(size * 6)`` and the engine truncates the
vertex size the same way, an *approximation*, because no source says how the
chip rounds it. Unknown: how the chip rounds a vertex size, what the multiplier
in the point sprite state vector 1030 does (Mesa never writes it; the IRIX driver
writes the GL size there), and the order of the clamp when the smallest exceeds
the largest. The engine raises to the smallest first and then caps at the
largest, so the largest wins; Mesa never sets them that way.

Texture coordinates for a point
-------------------------------

A point can carry coordinates the setup unit makes up. ``GB_ENABLE`` bit 0
turns it on for points and a two-bit source per texture starts at bit 16; a
source of 0 takes the vertex program's coordinates and 1 and 2 stuff them
(:src:`amd-r3xx-3d-registers-1.0 pp. 25-27`), *established*. The corner values
are in ``GA_POINT_S0``, ``T0`` (``0x4200``, ``0x4204``) and ``S1``, ``T1``
(``0x4208``, ``0x420c``): ``S0, T0`` belong to the lower-left corner, the one with
the larger window y, and ``S1, T1`` to the upper-right corner. AMD does not say
which way lower points in window coordinates; Mesa's blitter, its sprite mode
and the IRIX driver (image sha256 ``f3342b45...`` at ``0x7d74e8`` to
``0x7d74f4``) all agree, a *software expectation*. The coordinates run linearly
across the rectangle, evaluated at each pixel centre, so a pixel at (cx, cy) in
a rectangle from (x0, y0) to (x1, y1) gets
``S = S0 + (cx - x0) / (x1 - x0) * (S1 - S0)`` and
``T = T1 + (cy - y0) / (y1 - y0) * (T0 - T1)``, which is *inferred* (AMD:
the values are loaded from registers). The other two corners follow, so S
depends on x only and T on y only.

A stuffed texture takes two words, S and T, in the rasteriser's input packet at
the place its number gives among the vertex textures; ``RS_IP`` routes them to
the fragment program as for any texture, and a texture with vertex
coordinates keeps them (AMD R5xx p. 67). What the third component R of source 2
is for a point is *unknown*, and nothing reads it: the readback blit uses source 2
with a two-word packet, so the engine stuffs S and T for both sources. A texture
whose source is set while ``GB_ENABLE`` bit 0 is clear keeps the vertex
program's coordinates, where R5xx stuffs zeros (*inferred* for points).

Mesa's readback of a tiled buffer is one point of the region's size at its
centre, with ``GA_POINT_SIZE`` the region, ``GB_ENABLE`` ``0x00020001``,
``GA_POINT_S0``, ``T0``, ``S1``, ``T1`` the region's corner texel coordinates over
the texture size (``x1/w``, ``y2/h``, ``x2/w``, ``y1/h``), ``RS_IP_0``
``0x01610000``, ``RS_COUNT`` ``0x00040002``, ``RS_INST_0`` ``0x8``, (a *software
expectation*: Mesa 26.2.4's 15 draws of one pixel in a model run). For the 64 by
64 buffer, with ``S0, T0, S1, T1`` of 0, 1, 1, 0, pixel (x, y) gets ``S = (x +
0.5) / 64`` and ``T = (y + 0.5) / 64``: texel (x, y), the identity, and
exchanging ``T0`` and ``T1`` flips it, the test that tells the corner
orientation. A one-pixel point cannot (the centre of a one-pixel rectangle is
the mean of its corners either way), so the orientation is what the guest's
single-pixel reads leave open.

Mesa's sprite origin follows the GL default (upper left) for a window and
inverts it for a framebuffer object: ``UPPER_LEFT`` writes ``T0`` 1.0 and ``T1``
0.0, ``LOWER_LEFT`` the reverse. An 8 by 8 sprite at (16, 16) with
``LOWER_LEFT`` gives pixel (13, 13) ``S = 0.1875``, ``T = 0.8125`` (derived
from this section's rules and the GL ``gl_PointCoord`` definition; no dump has
a sprite).

The engine evaluates each coordinate as ``S0 + (S1 - S0) * n / d``, where
``n / d`` is the fraction across the rectangle, with an fp32 subtract, multiply,
divide and add, each truncated, which both back ends compute alike. This is an
*approximation*: no source gives the chip's arithmetic. The result is within
2^-21 of the exact value, relative to ``|S0| + |S1 - S0| n / d``, and exact where
every step is, as for corners 0 and 1 on a texel boundary of a power-of-two
texture and for a readback of a power-of-two region of a power-of-two texture.
Elsewhere it can differ from the exact value and from the ``f64`` evaluation the
model used before. Against
the latter, the share of fp32 words (fp24 words) that differ is 61.7 % (0.88 %)
for identity readbacks of any size, 49.4 % (1.52 %) for corners 0 and 1 at sizes
1 to 1024, 68.4 % (2.34 %) for random corners in [-4, 4), 84.4 % (3.83 %) for
random words and 46.4 % (0.69 %) for power-of-two spans with ``x1/w`` corners;
none of those sets changes ``floor(s * width)`` of the fp32 word. The
engine's fp24 lookup with 8 fraction bits does: across 269 texture widths,
817 of 282 million texel centres take another texel than the ``f64`` rule,
against 20,809 with the reciprocal form this replaced. A chip's readback of a
sprite of a size that is no power of two would settle it. The tests are
``stuffing_stays_within_four_ulp_of_the_scale_of_the_f64_one`` and
``stuffed_texel_boundaries_take_the_texel_the_f64_form_took``.

Not modelled: the user clip plane expansion of a point (``PS_UCP_MODE``),
point sprite state vectors 1030 and 1031 and anti-aliased points.

.. _sgi-ati-r300-tiled-3d:

Tiled colour, depth and texture surfaces
========================================

Mesa's gallium r300 driver (26.2.4) tiles every surface it can by default. The
colour buffer is micro and macro tiled, the depth buffer is micro tiled even
with ``RADEON_DEBUG=notiling`` (the switch Mesa reads; ``R300_DEBUG`` had
no effect in a model run of this build), and a texture takes the tile bits of
``TX_OFFSET``. The chip swizzles the address in the colour buffer unit, the Z
unit, the texture sampler and the scan-out from the tile bits; software only
sets them. Mesa passes ``RADEON_CS_KEEP_TILING_FLAGS`` and never sets
``RADEON_TILING_SURFACE``, so Linux leaves the tile bits as written and the CPU
sees a tiled buffer in raw memory order. Everything below is a *software
expectation* (Mesa 26.2.4 ``r300_texture_desc.c`` and ``r300_blit.c``, Linux
``eb5ca12536d3`` ``r300.c``, AMD's R3xx and R5xx guides), read in
:src:`voyager 0c8ae839 software/linux-sn2/r300-tiling.md`, unless a rating
says otherwise; no capture of a chip exists. The engine addresses all four
units through one function.

The tile bits of the three registers:

- ``RB3D_COLORPITCH0``: pitch in bits 13:1 (units of 2 pixels), macro tile
  bit 16, micro tile bits 18:17 (0 linear, 1 tiled, 2 square), byte-swap bits
  20:19, format bits 24:21. Mesa's ``0x00c30040`` is a 64-pixel pitch, macro
  and micro tiled, no swap, ``ARGB8888``.
- ``ZB_DEPTHPITCH``: pitch in bits 13:2 (units of 4 pixels) and the same tile
  and swap bits. Mesa's ``0x00040040`` is a 64-pixel pitch, micro 2 (square
  4 by 4), with ``ZB_FORMAT`` 0 (16-bit integer); ``0x00030040`` with
  ``ZB_FORMAT`` 2 (24-bit depth, 8-bit stencil) is the colour layout.
- ``TX_OFFSET_n``: byte swap in bits 1:0, macro tile bit 2, micro tile bits
  4:3, base in bits 31:5.

A micro block is 32 bytes and a macro tile 2048 bytes, 8 by 8 micro blocks. The
block sizes in pixels and the tile that holds 8 by 8 of them are *established*
(AMD R5xx acceleration guide, chapter 2, and Mesa's alignment table):

========== ======== ======== ======== ========= ========= =========
Pixel size Micro 0  Micro 1  Micro 2  Macro, 0  Macro, 1  Macro, 2
========== ======== ======== ======== ========= ========= =========
8 bit      32 x 1   8 x 4    none     256 x 8   64 x 32   none
16 bit     16 x 1   8 x 2    4 x 4    128 x 8   64 x 16   32 x 32
32 bit     8 x 1    4 x 2    none     64 x 8    32 x 16   none
64 bit     4 x 1    2 x 2    none     32 x 8    16 x 16   none
128 bit    2 x 1    none     none     16 x 8    none      none
========== ======== ======== ======== ========= ========= =========

Micro 0 is linear (one row of the block), 1 tiled and 2 square; the macro
columns are the tile that holds 8 by 8 of each. The 64-bit and 128-bit sizes are
*established* like the rest (Mesa's alignment table). Their offsets inside a
tile come from the same block function, so they are a *software expectation*
like the block order, and the tests check eleven surfaces of 8, 16, 64 and 128
bits per pixel: the page's eight vector rows, and three 128-bit rows worked from
its offset-bit table.

With ``bpp`` bytes per pixel, ``(mw, mh)`` the micro block, ``pitch`` the
surface's pitch in pixels, and ``bit(v, i)`` bit ``i`` of ``v``, the byte
offset of pixel (``x``, ``y``) from the base is::

    mbx = x / mw;  mby = y / mh
    in  = micro linear ? (x % mw) * bpp : ((y % mh) * mw + x % mw) * bpp
    no macro tile:  (mby * (pitch / mw) + mbx) * 32 + in
    macro tile:     tile * 2048 + blk * 32 + in
        tile = (mby >> 3) * (pitch / (8 * mw)) + (mbx >> 3)
        blk  = bit(mbx,0) | bit(mby,0) << 1
             | (bit(mbx,1) ^ bit(mby,2)) << 2 | (bit(mbx,2) ^ bit(mby,1)) << 3
             | (bit(mbx,2) ^ bit(mby,3)) << 4 | (bit(mbx,3) ^ bit(mby,2)) << 5

A surface with no tile bit is in raster order, ``(y * pitch + x) * bpp``, with
any pitch. The pitch of a tiled surface is a whole number of micro blocks, or of
macro tiles with the macro bit, and its base is 32-byte aligned, or 2048-byte
aligned with the macro bit (Mesa pads to both; AMD's R5xx guide gives the
multiples and *inferred* for the R300 and R350). A draw with a tiled surface
that breaks one is refused with a note.

The geometry, the micro block's row-major pixel order (Mesa 7.11's texture
upload code) and the macro-linear form are *established* or a *software
expectation* as the sources above say. ``blk``, the order of the 64 blocks
inside a macro tile, is a *software expectation* from one source: the address
routine of the shipped Onyx4 IRIX GL driver (image sha256
``f3342b4598e524338af90dcc208f08f93423ed3c49f19e47feb2bf40c625ef2e``, at
``0x7da320``), which is also the scan-out order above; it has never been
compared with silicon. That the colour buffer, Z unit and sampler share the
order is a *software expectation* (Mesa's split colour clear writes colour
memory through the Z unit with the colour buffer's tile bits). The pipe count
does not enter any address, a *software expectation*: it only steers Hyper-Z
memory, and the R350 and R420 use the one formula, *inferred*.

Three points are *inferred*, and a guest readback test (a program that labels
each dword with its own index and reads it back through each unit) settles them:

- The order of blocks in a macro tile of a surface with an odd number of tiles
  per row. The formula takes ``bit(mbx, 3)`` and ``bit(mby, 3)`` from the
  absolute block column and row; the alternative is the tile's own index
  parity. The two agree with an even number of tiles per row, which is every
  captured surface (64 pixels wide) and every published example. Mesa pads
  some textures to an even tile count, so a guest seldom reaches the question.
  The function is the one place to change it.
- Whether the sampler's macro switch tests the height as well as the width
  (below).
- That a Z-unit write of a clear covers whole micro blocks (below).

The colour buffer
-----------------

A draw targets a colour buffer of one of six formats (``RB3D_COLORPITCH0``
bits 24:21). The value and the name are *established* (AMD's R3xx guide, which
defines ten and no more); the width of each lane is a *software expectation*
(Mesa 26.2.4 pairs the value with a Gallium format, and its sampler format for
the same bits), and so is that lane C0 is the least significant:

======= ============= ======= ==========================================
Value   Name          Bytes   Lanes C0, C1, C2, C3, in bits
======= ============= ======= ==========================================
6       ARGB8888      4       8, 8, 8, 8
4       RGB565        2       5, 6, 5 (no alpha lane)
3       ARGB1555      2       5, 5, 5, 1
15      ARGB4444      2       4, 4, 4, 4
9       I8            1       C2 only, 8
10      ARGB16161616  8       16, 16, 16, 16
======= ============= ======= ==========================================

The shader writes four 8-bit components (``US_OUT_FMT`` format 0, the one Mesa
writes for every format of 32 bits or less, a *software expectation*), or for
the 64-bit target four 16-bit ones (format 5, C4_16, which Mesa writes for
R16G16B16A16); a draw with another output format, or with ``OUT_SIGN``, is
refused. Each of ``C0_SEL`` to ``C3_SEL`` picks the channel a lane takes, so
Mesa's BGRA order (blue in C0) and an RGBA order both work; the selects of the
lanes the format stores must differ. An I8 buffer stores lane C2 alone, which
Mesa feeds red (for R8, L8 and I8) or alpha (for A8) and leaves the other
selects at 0 (*software expectation*, Mesa's own comment on the I8 format);
those selects may repeat. Values 0, 1, 2, 5 and 14 are R5xx formats and 8 is
reserved (*established*); 7, 11, 12 and 13 are refused with their name as not
modelled.

The 8-bit lane is narrowed to the stored width by keeping its top bits, so a
565 write is the top 5, 6 and 5 bits and the one alpha bit of 1555 is bit 7 of
the 8-bit alpha. That is *inferred*: AMD names truncate, round and table dither
for ``RB3D_DITHER_CTL`` and gives no arithmetic, and Mesa writes mode 0. The
other modes, and ``FG_ALPHA_FUNC`` bit 20, are refused as before. A 64-bit lane
is the shader's value rounded to 16 bits, an *approximation* (the guide gives no
rounding).

Bit k of ``RB3D_COLOR_CHANNEL_MASK`` gates stored lane Ck, whatever channel its
select feeds (a *software expectation*: Mesa's eight mask tables agree with it
for every format). A bit for a lane the format lacks gates nothing. A mask that
disables every lane the format stores writes nothing (*established*, the guide).

Mesa blends no 16-bit unorm target and the lane meaning of a one-byte target is
*unknown*, so a draw that blends into an I8 or 64-bit buffer is refused. For the
others, a blend reads the stored pixel and widens each lane to 8 bits by
replicating its top bits, an *approximation*: no source says how the buffer
widens. A format without an alpha lane reads destination alpha 255, also an
*approximation*: no source says what the buffer returns. The result is narrowed
as above. Mesa passes a 565 draw's destination-alpha factors through unchanged
on a little-endian host (a *software expectation*), so only a guest that blends
that way sees the value.

The macro bit and micro 0, 1 or 2 are accepted where :ref:`the table above
<sgi-ati-r300-tiled-3d>` has a block for the pixel size; micro 3 is reserved and
the byte-swap bits (a little-endian guest never sets them) are refused. Mesa
26.2.4 tiles every 16-bit colour buffer with the square block (*software
expectation*). The scissor and the frame-buffer extent are cut to whole tile
rows. Raster-order buffers (the Onyx4 driver's) are unchanged.

The depth buffer
----------------

The Z unit takes the same bits. It supports the square 4 by 4 micro block at 16
bits (``ZB_FORMAT`` 0) and the 4 by 2 block at 32 bits (``ZB_FORMAT`` 2); the 8
by 2 block at 16 bits is refused because AMD lists it as not a Z layout and
what the chip does is *unknown*. The stencil is the low byte and the depth the
upper 24 bits of a 32-bit word, as before. Mesa micro tiles Z always, so
``0x00040040`` is Mesa's whole depth buffer on an R350.

``ZB_FORMAT`` has three values and the guide defines no others (*established*):
0 is 16-bit integer, 1 is 16-bit compressed (13E3, a Hyper-Z format that Mesa
never selects) and 2 is 24-bit integer with the 8-bit stencil in the least
significant bits. The model draws 0 and 2 and refuses 1 and the reserved values
3 to 15. The Z unit does not dither (*established* for the R5xx guide, carried
over as *inferred*); the model rounds a depth to the nearest value of its width,
an *approximation* because no source gives the rounding.

``ZB_BW_CNTL`` bit 5 (``ZB_CB_CLEAR``) makes the Z unit write a second copy of
each shaded fragment into colour memory. Mesa clears a macro-tiled 16- or
32-bit colour buffer this way: it sets ``ZB_DEPTHOFFSET`` to the colour base
plus the pitch times half the height (rounded up to a macro tile row),
``ZB_DEPTHPITCH`` to the colour pitch bits, ``ZB_FORMAT`` 2 or 0 to match the
pixel size, and ``ZB_DEPTHCLEARVALUE`` to the packed colour, then draws the
upper half of the buffer. The colour unit writes the upper half and the Z unit
writes the same rectangle at ``ZB_DEPTHOFFSET``, the lower half, with the
clear value and no read of the old contents (R3xx guide, ``ZB_BW_CNTL``).
Linux allows the bit, and the engine models only that use: a depth or stencil
test with the bit set is refused. A 16-bit clear value is the low half of
``ZB_DEPTHCLEARVALUE``. The model writes the covered pixels; whether the chip
writes whole micro blocks, so that a rectangle that ends inside one overwrites
its other pixels, is *inferred* from the guide and not modelled. The other
``ZB_BW_CNTL`` bits are Hyper-Z (bits 0, 2, 3 and 4), which Linux refuses
without ownership and Mesa asks for only on an R5xx part. The model refuses a
draw with any of them set (``HIZ_ENABLE``, fast fill and the compression
bits), and no fast-clear or compression memory exists.

Textures
--------

``TX_OFFSET`` bit 2 (macro) and bits 4:3 (micro: 1 tiled, 2 square at 16 bits)
tile the whole chain, with the sizes of the table above for the texel size. A
level that is smaller than a macro tile falls back to macro-linear (micro
tiled, rows of micro blocks). An R300 macro tiles a level whose width and
height are each greater than the macro tile's, a *software expectation*
(Mesa and xf86-video-ati agree). On an R350 each need only be at least the
macro tile's: Mesa says so and xf86-video-ati keeps the strict rule, so
this is *inferred*. An R420 takes the second rule, a *software expectation*
(both drivers; :re:`voyager software/linux-sn2/r300-tiling.md#62-macro-switch-and-mip-levels
@b760e2da4faa; software expectation; software`). AMD's R5xx guide states the rule for
the width; the engine tests the height too, *inferred*, and ignores the bit
that selects the strict rule.
A level's place in memory is Mesa's: levels follow from the largest, each with
its width rounded to the tile it uses (the macro tile when macro tiled, else the
micro block) and its height rounded to the same tile; a texture with
``TXPITCH_EN`` takes its pitch from ``TX_FORMAT2``, which Mesa pads to an even
number of macro tiles. That the sampler computes level offsets the way Mesa's
allocator places them is why Mesa works, not a statement about the chip.
Mesa reads a tiled buffer back with a textured point (:ref:`sgi-ati-r300-points`):
the texture side of that is this path.

.. _sgi-ati-r300-tex-formats:

Texture formats
---------------

``TX_FORMAT1`` bits 4:0 name the layout of up to four components, component 0
in the least significant bits; the name lists the widths from component 3
down. The codes and names are *established* (AMD's R3xx guide lists 0 to 14 and
18 to 30), and the pairing of a code with the Gallium formats it serves is a
*software expectation* (Mesa 26.2.4). The unit reads:

====== ============== ===== ====================== =============================
Code   Name           Bytes Components, 0 first    Mesa uses it for
====== ============== ===== ====================== =============================
0      8              1     8                      A8, L8, I8, R8; an 8-bit copy
1      16             2     16                     Z16
2      4_4            1     4, 4                   two-channel 4-bit formats
3      8_8            2     8, 8                   L8A8, R8G8
4      16_16          4     16, 16                 Z24S8 and X8Z24 (see below)
5      3_3_2          1     2, 3, 3                R3G3B2
6      5_6_5          2     5, 6, 5                B5G6R5
7      6_5_5          2     5, 5, 6                none
8      11_11_10       4     10, 11, 11             none
9      10_11_11       4     11, 11, 10             none
10     4_4_4_4        2     4, 4, 4, 4             B4G4R4A4; a 16-bit copy
11     1_5_5_5        2     5, 5, 5, 1             B5G5R5A1
12     8_8_8_8        4     8, 8, 8, 8             the 32-bit formats; a 32-bit copy
13     2_10_10_10     4     10, 10, 10, 2          B10G10R10A2, R10G10B10A2
14     16_16_16_16    8     16, 16, 16, 16         R16G16B16A16; a 64-bit copy
====== ============== ===== ====================== =============================

Codes 15 to 17 are DXT1, DXT3 and DXT5 in Mesa and Linux only, 18 to 30 are
the video, MPEG and floating-point formats and 31 is ATI2N on the R420. The unit
refuses them by number.

A component of ``n`` bits is read as its value over 2^n - 1, a float from 0 to
1 (*inferred*: the R5xx guide says so for 8-bit components, and the R3xx guide
is silent), truncated to the shader's float width, an *approximation*. The four
select fields pick, for each channel the shader sees, one component or the
constant 0 or 1 (*established*), which is how a one-channel format gets its
alpha and its unused channels. A Z24S8 texture is sampled as code 4 with every
select on component 1 on the R300, R350 and R420 (the R5xx has a 24_8 format
behind ``TXFORMAT_MSB``), so a depth texture there has 16 bits of depth, the
top 16 of the 24 (*software expectation*, Mesa's choice for a depth texture;
that the chip has no more is *inferred*). The border colour register is 32
bits, so a border wrap of a 64-bit texel is refused; Mesa's border for the
16-bit formats is that register's raw texel.

Limits
------

Not done, so a draw that needs one is refused with a note or, where the chip's
registers are only stored, does nothing: the R420's Hyper-Z tables (Hi-Z, Z-mask
and colour mask, which its pipe count changes) and its 4x multisample colour order;
Hyper-Z and its memory; byte-swapped surfaces; cube-map faces and volume layers (the texture unit
already refuses them); micro tiled scan-out (Linux refuses it, and the fbdev
buffer is untiled); a partial micro block write by the clear; and texture formats
beyond those of :ref:`sgi-ati-r300-tex-formats`. The tiled addressing of the colour, depth and texture memory is in the
engine's fragment store and lookup, which run on the host, and never read or
write an untiled layout.

Features no Linux guest asks for
--------------------------------

Four features are outside the model because the public stack never reaches
them. That is read from Linux ``radeon`` (``d89e1d186ec9``), Mesa 26.2.4's
``r300`` driver and xf86-video-ati 6.14.6, *established* for that code; the IRIX
driver is not covered, and what the silicon does is *unknown* for each.

- **Scan-out from system memory.** ``radeon`` pins every display buffer in
  video memory: the legacy CRTC (the path of the R300 to the R420), page flips,
  the fbdev buffer, dumb buffers and the cursor. X.Org and Mesa allocate
  display buffers in video memory too; Mesa's scan-out flag changes a
  texture's layout and not its placement. Whether the display controller can
  fetch through the AGP window is *unknown*: no public AMD document lists
  ``DISPLAY_BASE_ADDR``. Linux, ``radeonfb`` and X.Org set
  ``DISPLAY_BASE_ADDR`` (head 2: ``CRTC2_DISPLAY_BASE_ADDR``, stored with or
  without a monitor) to where video memory starts in the card's address space
  and ``CRTC_OFFSET`` to an offset from it. A head scans from their sum,
  decoded through ``MC_FB_LOCATION``, a *software expectation*
  (:re:`voyager software/linux-sn2/r300-out-of-scope.md#22-whether-the-crtc-address-can-name-the-gtt-is-unknown
  @b760e2da4faa; software expectation; software`). The model takes bits 26:0
  of ``CRTC_OFFSET`` as the offset and ignores bits 31:27, an
  *approximation*: Linux keeps a buffer for this CRTC below ``1 << 27`` and
  names bits 30 and 31 ``GUI_TRIG_OFFSET`` and ``OFFSET_LOCK``, but whether
  the hardware masks the offset there is *unknown*, so a head pointed 128 MiB
  or more past the base shows the wrong memory. A sum outside board memory, the AGP
  window included, leaves the head's previous picture and logs a note.
- **Hyper-Z.** Mesa asks for it only on an R5xx part or with
  ``RADEON_HYPERZ``, and its configuration keeps compositors off it. Linux
  refuses the ``ZB_BW_CNTL`` bits unless the process owns Hyper-Z, and
  silently clears ``SC_HYPERZ`` bit 0. A draw with ``SC_HYPERZ`` bit 0 or any
  of ``ZB_BW_CNTL`` bits 0, 2, 3 and 4 set is refused with a note, and the
  Hi-Z and Z-mask clears are noted and do nothing. The Hi-Z and Z-mask tables
  (10240 and 4096 dwords for each pipe in Mesa's chip table) are on-chip RAM
  and take no board memory (*inferred*: Mesa writes offset 0 for them).
- **CMASK**, the colour compression of a multisample buffer. It needs a
  buffer with samples and ownership the kernel grants first come, first served.
  A draw with ``RB3D_CCTL`` bit 9 or 10 set is refused with a note and the
  clear does nothing.
- **Multisample anti-aliasing.** The visuals with 2, 4 or 6 samples are
  advertised, but ``glxgears``, ``es2gears`` and ``eglkms`` never choose one
  unless asked (``-samples`` or ``EGL_SAMPLES`` above 0), and a single-sample
  buffer leaves ``GB_AA_CONFIG`` at 0. The kernel does not gate that register.
  A draw with ``GB_AA_CONFIG`` bit 0 set is refused with a note, not drawn with
  one sample, and so is a draw with ``RB3D_AARESOLVE_CTL`` bit 0 set (the
  resolve mode, *established* as AMD text,
  :re:`voyager devices/rb3d/registers.md#register-aaresolve_ctl
  @2c6e2008f01d; established; spec page`), which would otherwise draw into the
  colour buffer and leave the resolve buffer untouched. Both registers store
  either way.

Each becomes needed when a test or application sets ``RADEON_HYPERZ`` or asks
for a multisample visual, or when a driver other than those three runs. Mesa
cannot fall back: the kernel grants the ownership requests without looking at
the chip, so the registers and packets reach the model. The block orders of the
Hi-Z, Z-mask and CMASK tables are not verified against silicon and are the
first thing to write for any of them.

.. _sgi-ati-r300-gtt:

Surfaces in system memory
=========================

Mesa reads a tiled buffer back by drawing it into a staging buffer with a
textured point, and uploads a texture by drawing a staging buffer into it.
Linux's ``radeon`` places such a buffer in the GTT: the relocation names the GTT
domain and the checker adds the buffer's address in the AGP window,
``gtt_start`` plus its offset, to ``RB3D_COLOROFFSET0``, ``ZB_DEPTHOFFSET`` or
``TX_OFFSET_0`` (*software expectation*: Linux ``eb5ca125`` ``radeon_cs.c``,
``radeon_agp.c``, Mesa 26.2.4's staging buffers in ``r300_blit.c`` and
``r300_texture.c``; in a model run with Mesa's defaults the staging buffer's
relocation decodes as the GTT). Linux programs ``MC_FB_LOCATION`` to the board
memory (start at 0 on the Prism), ``MC_AGP_LOCATION`` to the window (start in
bits 15:0, top in bits 31:16, 64 KiB units, ``gtt_start`` and ``gtt_end``) and
``AGP_BASE`` to the window's start on the bus; a card with no AGP gets
``0x0fffffff`` (an empty window) and an ``AGP_BASE`` of 0 (*software
expectation*, ``r300_mc_program``).

The engine decides where a surface's address (a colour, depth or texture base)
lands, once, when it reads the draw's registers:

1. An address from ``MC_FB_LOCATION``'s start inside the board memory is board
   memory, as always.
2. Otherwise an address inside the ``MC_AGP_LOCATION`` window, when
   ``AGP_BASE`` is not 0, is system memory at the same address on the card's
   bus: the engine reads and writes it through the card's DMA, the path the
   command processor fetches its ring and indirect buffers by, so on the Prism
   the TIOCA's GART (:ref:`sgi-tioca`) translates it and decides what it
   reaches. The card's address and its bus address are one number
   (*inferred*: the command processor's addresses are used on the bus
   unchanged, and Linux sets ``AGP_BASE`` to the window's start). A window
   whose start is not ``AGP_BASE``, or with ``AGP_BASE_2`` set, is refused when
   a surface needs it: what the card adds is *unknown*.
3. Anything else is as before: below the frame-buffer window is refused, and
   past the board memory a store is dropped and a read is zero (the read says
   so in a note).

That the card sends an address in the AGP window to the bus and one in the
frame-buffer window to its memory is the meaning of the two location registers
(*inferred* from their names and from Linux's use; AMD's guides give no
decode, and no capture of a card exists). Which of the two wins when the
windows overlap is *unknown*; the model takes the board memory. Whether the
card's AGP enable, in the AGP capability's command register, gates the window
is *unknown*, and the engine does not see that register: a programmed window
and a non-zero ``AGP_BASE`` stand for it. The Onyx4's card is on a PCI bus and
a stream that never programs the window keeps the old behaviour whatever its
addresses are.

A surface in system memory is drawn, cleared (the point clear and the Z unit's
copy of it) and sampled exactly as one in board memory is: the same tiled or
linear address in the surface, one DMA access per pixel read or written, no
cache. The stores happen inside the draw, in order, before the stream's fence
retires, so a processor that reads the buffer after the fence sees the pixels;
the DMA marks the pages dirty as the command processor's writes do. A buffer
of 1024 by 768 pixels costs a bridge access for each pixel, which is slow
(*approximation*; the scan-out does not need it). A failed access, a GART entry
that is not valid or an address no memory answers, drops the pixel's store or
reads zero, logs the DMA with ``-d guest_errors`` (once for each 4 KiB page and
direction) and goes on; the bridge latches its own error as for a failed ring
fetch. The machine never
stops for it.

Not modelled: scan-out from system memory (the CRTC offsets and the cursor stay
in board memory), byte-swapped buffers (refused, as in board memory) and the
write-combining of the card's memory controller. The engine stores and samples
system memory on the host, as it does board memory.

.. _sgi-ati-r300-gtt-gpu:

With x-gpu=on
-------------

These rules are part of :ref:`sgi-ati-r300-gpu`. A draw that stores to or
samples from system memory runs alone. The host waits for the draws before it
and writes the fences and interrupts that waited for them, runs it once
without storing to find the 4 KiB pages it reaches, reads those pages, runs
it, and writes back the 32-bit words it stored, before it parses any further.
A fence with no unretired draw ahead of it is not held, and may be written
after this draw's stores. Vertex arrays, index buffers, the ring and indirect
buffers in system memory are read by the CPU as the stream is parsed, while
batches run; they do not make a draw run alone.
Of a surface it reads the pages that covered fragments can reach, and of a
texture the pages the lookups sample; a lookup whose coordinates come from an
earlier one takes another run without storing. Other words of a page are
left alone. A page with no valid GART entry reads as zero and drops stores,
with the fragment counts of the CPU engine.

The bridge latches what the CPU engine would have it latch. The pipeline asks
whether a page translates without accessing it, so a page read ahead that no
fragment reaches, hidden by the depth or stencil test for one, latches nothing
(``a_depth_hidden_fragment_over_an_invalid_page_latches_nothing``). After the
draw has written its words back, it repeats as a read one access the fragments
had refused, with that access's address and width, once if they made one and
twice if they made more. The bus splits it into aligned pieces of up to four
bytes as it splits the CPU engine's, and each piece sets the TIOCA's first
error or, after that, its repeated error
(``the_bridge_hears_one_refused_pixel_as_once_and_two_as_twice``). The CPU
engine raises the error interrupt at its first refused access, part way through
the draw. A valid page read ahead does mark the TIOCA's translation buffer
used, an *approximation*; no test covers it. The notes and the addresses that
``-d guest_errors`` lists are a host log only, which no register carries: the
pipeline notes one refused access of each kind in a 4 KiB page and one refused
lookup a draw, where the CPU engine notes many, an *approximation*; no test
covers the draws where the two logs differ.

Known limitations:

- A system memory draw is a flush point, and on the host it can cost more than
  on the CPU engine. Median per 64 by 32 draw, RTX 4090 and llvmpipe, release
  build, host load above 300:

  ============== ======== =============== ===================
  target         board    system memory   CPU engine, system
  ============== ======== =============== ===================
  4090 colour    1.8 ms   3.5 ms          2.9 ms
  4090 texture   1.2 ms   6.2 ms          3.4 ms
  llvmpipe col.  1.6 ms   4.1 ms          4.0 ms
  llvmpipe tex.  1.7 ms   5.6 ms          3.5 ms
  ============== ======== =============== ===================

- The draw waits on the GPU several times to read back its page records, which
  one read could do.
- Behind a :term:`Bridge`, a read that a target drops latches a read timeout and a
  dropped write latches nothing, so reading a page ahead, or repeating a refused
  store as a read, would report an error for a draw that only stores there; no
  catalogued machine puts the card behind a Bridge.

The pipeline writes back a whole word where the CPU engine writes only the
1 or 2 bytes of an 8- or 16-bit pixel, an *approximation*. The two agree only
if the guest writes no part of such a word while the draw runs: the write-back
replaces what the guest wrote there. This is untested.

The pipeline reads and writes a draw's pages through the GART as it is while the
draw runs. The CPU engine has the bridge translate at every access, and it draws
in slices, between which the guest can rewrite the table. So the two differ
when the guest rewrites an entry under a draw that is part-drawn, an
*approximation*; this is untested. How the real bridge orders a table write
against DMA already in flight is *unknown*; a bridge specification or a
measurement on a Prism would settle it.

.. _sgi-ati-r300-linux-3d:

The stream Linux and Mesa send
==============================

On the Prism the stream comes from Linux's ``radeon`` driver, which checks each
command buffer before the engine sees it, and from Mesa's gallium r300 driver
(or a program that builds the same packets). Everything in this section is a
*software expectation*: it is what the public drivers allow and write
(:src:`voyager 024fa20 software/linux-sn2/r300-3d-stream.md`, which reads
:src:`linux eb5ca125 drivers/gpu/drm/radeon/r300.c` and
:src:`mesa 9ce7a2ef35ae src/gallium/drivers/r300/r300_render.c`). Which Mesa the
Prism's image carries is *unknown*. Nothing here says what the silicon does.

A stream shaped like Mesa's, for a clear and a triangle on a 64 by 64
``ARGB8888`` buffer, runs on the engine with the buffer linear (the client sets
``RADEON_DEBUG=notiling``; in a model run the same program sent 3 command buffers with it and
18 without) or with Mesa's default tiling
(:ref:`sgi-ati-r300-tiled-3d`):

- Mesa's clear is one ``PRIM_POINTS`` immediate draw whose ``GA_POINT_SIZE`` is
  the whole buffer, so the clear is the point-as-rectangle path of the draw
  above, an *approximation*. A rectangle larger than the point size field holds
  (10922 pixels, the field being in sixths of a pixel) is drawn as a quad
  instead.
- The viewport scale and offset are written at ``0x1d98`` to ``0x1dac``, the
  only viewport offsets Linux lets through; it refuses ``0x2098`` to
  ``0x20ac``, where the IRIX driver writes them. AMD's R3xx guide names both
  ranges as the same six registers (:src:`amd-r3xx-3d-registers-1.0 pp. 82-83`),
  *established* as a statement of the guide. The model keeps one viewport: a
  write to either offset changes both, a read of either gives the last value
  written to the pair, and a draw uses it, so a stream that writes both ranges
  gets whichever it wrote last. The read through the other offset is *inferred*.
- The immediate draw's vertices ride in the packet, ``VAP_VTX_SIZE`` dwords
  each. A draw of more than 32 dwords takes ``LOAD_VBPNTR`` and
  ``DRAW_VBUF_2`` instead. Mesa sets bit 5 of ``LOAD_VBPNTR``'s first dword
  (prefetch) on a draw without an index buffer, and Linux counts arrays with
  the low five bits only; the model does the same, so the bit has no other
  effect.
- Mesa 26.2.4 (a *software expectation*, seen in a model run on the Prism's guest
  with ``RADEON_DEBUG=notiling``) writes
  select 7 in a vertex-program source swizzle for each component the
  destination's write mask drops: a ``vec2`` varying writes ``x`` and ``y`` and
  names ``7`` for the rest, and ``gl_PointSize`` writes ``x`` alone. Selects 6
  and 7 are reserved in the register guide's source encoding (0 to 3 pick a
  component, 4 forces 0.0, 5 forces 1.0). The model accepts them for a
  component that no kept result lane depends on, and refuses them for one it
  reads: the dot product and the clamped multiply read all four components, the
  math engine reads ``w``, and a replicate-x output keeps ``x`` whatever the mask
  says. What the chip does with 6 or 7 on a read component is *unknown*, and so
  is the value a dropped lane reads through them (the model gives 1.0; no
  result depends on it).
- A fragment instruction's alpha half names its operands with selects 0 to 8
  (the three sources' ``x``, ``y`` and ``z``) and 9 to 11 (their ``w``). Mesa
  packs an alpha constant as a ``y`` of a colour source, so the guest's
  ``v * vec4(.5, 1, .5, 1) + vec4(.25, 0, 0, 0)`` reads its alpha operands from
  selects 4 and 7. Read through the alpha half's own addresses they give alpha
  128, which is what the guest saw; read through the colour half's addresses
  they give 255. The model takes selects 0 to 8 through the colour half's
  addresses, as AMD's R3xx guide has it (pp. 59 to 60, *established* as a
  statement of the guide; the guest's result and Mesa's names, ``SRC0C_X``,
  agree). Only one engine unit test named such a select with different colour
  and alpha addresses, and it changed; whether an IRIX driver stream does is
  *unknown*.
- The colour half's selects 12 to 14 (a source's ``a`` in all three lanes) read
  the register the *alpha* half's address names, as the alpha half's own selects 9 to 11
  do. AMD's R3xx guide names both ``srcN.a`` and calls ``srcN.rgb`` and ``srcN.r`` the
  colour half's (pp. 61 to 63; the ``.aaa`` selects are on p. 63), so this is *inferred* from
  the names. Mesa 26.2.4 relies on it (a *software expectation*): its swizzle table maps
  ``www`` to ``SRC0A`` (:src:`mesa 96cb43121031 src/gallium/drivers/r300/compiler/r300_fragprog_swizzle.c`)
  and its emitter writes the alpha address of each source beside the colour address
  (:src:`mesa 96cb43121031 src/gallium/drivers/r300/compiler/r300_fragprog_emit.c`).
  A guest program of a hundred dependent steps packs every fourth constant into the ``w`` lane
  of a constant that only an alpha address names, in an instruction whose colour address
  names a temporary. The ``a`` lane of selects 29 to 31 (``srcN.abg``) is *unknown*: the
  model reads it through the colour address.
- Mesa's ``discard`` is a ``TEXKILL`` on a temporary that three ALU instructions
  fill. Replayed through the model, the guest's buffer shows ``v.r - 0.5`` in
  the alpha lane of that temporary and ``x``, ``y`` and ``z`` never negative.
  The model kills when any of the four components is negative (an
  *approximation*) and draws exactly the pixels GLSL says; a rule that looked
  at ``x``, ``y`` and ``z`` alone would kill nothing.
- A vertex stream element is one to four floats, four bytes (two colour
  orders), or two or four 16-bit values (``SHORT_2``, ``SHORT_4``); the fixed
  types take ``SIGNED`` and ``NORMALIZE``
  (:src:`amd-r3xx-3d-registers-1.0 pp. 75-77`, *established*).
  ``VAP_PSC_SGN_NORM_CNTL`` picks one of three signed normalisations for each
  element. The guide gives the third as ``(2v + 1) / 2^n``, but its examples
  divide by ``2^n - 1``, which the model does (*inferred*). The two packed
  10-bit types and the reserved method are refused. How the chip rounds a
  normalised value is *unknown*; the model cuts toward zero.
- Mesa gives each vertex stream element its own ``LOAD_VBPNTR`` array and marks
  ``LAST_VEC`` once, on the last element of the stream program (a float4
  position and a float4 colour: two arrays of 4 dwords, one end). The IRIX
  driver's streams end every array. The model takes the program up to its first
  ``LAST_VEC`` and, if the elements (with their skipped dwords) fill the
  arrays' sizes exactly, one array after another, runs it that way; any other
  stream is read as before, one ``LAST_VEC`` per array, and is refused when
  those do not match. Which of the two ends an array in the chip is *unknown*.
- Linux accepts twelve type 3 opcodes: ``NOP``, ``LOAD_VBPNTR``,
  ``INDX_BUFFER``, the three draws and their second forms, and the three
  clears. It refuses ``SET_SCISSORS``, ``WAIT_FOR_IDLE`` and the four opcodes
  only the IRIX driver sends. It refuses Hyper-Z, fast fill and the three clears
  unless the client asked for them, which Mesa does only on an R5xx part or
  with ``RADEON_HYPERZ``, so a Linux stream does not reach the clears the
  engine notes and ignores.
- A stream ends with the kernel's own fence: cache flushes, a wait for idle,
  two writes of ``HOST_PATH_CNTL``, the sequence number in a scratch register
  and the software interrupt. Linux, with write-back off on an AGP card, reads
  the scratch register by MMIO and learns of the fence at the next half-second
  watchdog tick, so each submit costs at least that much guest time.
- Mesa writes ``VAP_VSM_VTX_ASSM`` (``0x2184``) with every vertex layout. A
  card with a monitor stores it and nothing reads it. The IRIX driver writes it
  as well, and a card without a monitor, as on the Onyx4, still notes the write
  as an undefined register.
- ``GB_Z_PEQ_CONFIG`` (``0x4028``) and ``0x4be8`` are not defined on the X1 and
  X2: Linux takes the first only from the RV350 on and the second only on an
  RV530, and Mesa writes the first only on an RV350 or later, so an R350 stream
  has neither. ``GB_PIPE_SELECT`` (``0x402c``), through which an R420 reports its
  pipes, is not defined on them either; the model has the R350's two pipes. The
  X3's registers are in :ref:`sgi-ati-r300-r420`.

Not modelled, so a draw that needs one is refused with a note and the stream
goes on:

- Texture stuffing of a line (``GB_ENABLE`` bit 1) and of a triangle, and the
  third component of a point's stuffed coordinates (:ref:`sgi-ati-r300-points`).
- Flat shading (the flat setting of ``GA_COLOR_CONTROL``). A triangle whose
  vertices all carry one colour is drawn by the smooth path and shows that colour.
- Colour formats other than ARGB8888, 565, 1555, 4444, I8 and the 64-bit one
  (UV88, 128-bit, FP16, YUV, 2101010), fixed-function fog, textures other than 2D in the formats of
  :ref:`sgi-ati-r300-tex-formats`, occlusion queries (``SU_REG_DEST``, ``ZB_ZPASS_ADDR``: noted, no result
  is written back), and the flush and busy bits of the cache control registers.

An R420 differs in the pipe count, ``SU_REG_DEST``, ``GA_ENHANCE``, the vertex
program's length rule, the fragment code (banked, up to 512 ALU and 512 texture
instructions and 64 temporaries) and the size limits. Linux's checker adds
66 registers to its safe set and removes none. ``product=x3`` implements that
set, and a Mesa stream for an R420 runs on it (:ref:`sgi-ati-r300-r420`); the
X1 and X2 do not define those registers, so such a stream is refused there.

.. _sgi-ati-r300-r420:

The R420 (product x3)
=====================

The R420 is the chip of the FireGL X3-256. The model draws with the R350's
engine and adds what the R420 needs of a driver's stream. Every R420 row below
is a *software expectation*: it is what Linux's ``radeon`` and Mesa's r300 driver
write and read on an R420
(:src:`voyager 61b710e software/linux-sn2/r420-delta.md`), applied to captured R350
streams. No R420 was run and no stream from one is held, so what the chip does
with any of it is *unknown*; the model's behaviour is an *approximation* where
the rows say so. The X1 and X2 keep their behaviour, byte for byte.

**Start-up.** ``r420_init`` and ``r420_startup`` write, in this order, what the
kernel needs before a client's first command buffer; the model stores each and
the ones in bold have an effect:

.. list-table::
   :header-rows: 1

   * - Step
     - Register (offset) and value
     - The model
   * - ``r420_pipes_init``
     - ``GA_ENHANCE`` (``0x4274``) ``0xf``
     - a 4-bit register; bits 2 and 3 are AMD's ``REG_READWRITE`` and
       ``REG_NOSTALL``, which the R5xx guide calls R520 fields, so their effect
       on an R420 is *unknown*
   * - same, read
     - ``GB_PIPE_SELECT`` (``0x402c``), pipes are bits 13:12 plus one
     - **reads ``0x00003fe4``**: pipe ids 0 to 3, mask ``0xf``, four pipes. Bits
       13:12 are what Linux decodes (*software expectation*); the rest follow
       the R5xx guide's layout (:src:`amd-r5xx-acceleration-1.5 pp. 190-191`)
       with ``BAD_PIPES`` left 0, an *approximation*, because the guide's table
       and prose disagree about it. A write is stored and read back as
       ``0x00003fe4``
   * - same
     - ``SU_REG_DEST`` (``0x42c8``) ``0xf`` and ``GB_TILE_CONFIG``
       (``0x4018``) ``0x1f``
     - ``SU_REG_DEST`` is a 4-bit register, reset ``0xf``; ``GB_TILE_CONFIG``
       stores what it is given. Its pipe field is 0, 3, 6 or 7 for one to four
       pipes and the hardware reduces it to the fused count, which cannot show
       on a four-pipe part
   * - same
     - ``DST_PIPE_CONFIG`` (``0x170c``) and ``RB2D_DSTCACHE_MODE``
       (``0x3428``), read, then written with bit 31, and bits 8 and 17, set
     - stored
   * - ``r100_cp_init``
     - ``R420_cp.bin`` through ``CP_ME_RAM_ADDR``, ``_DATAH``, ``_DATAL``
     - 256 pairs of 8 and 32 bits are accepted, the address wraps. The image
       differs from the R300's in 155 of 256 pairs and no code reads either
       back, so a model that decodes the packets natively needs only one. The
       last four entries (``0xfc`` to ``0xff``) are the microengine's semaphore
       words (:src:`amd-r5xx-acceleration-1.5 p. 56`); both images leave them
       zero. The model stores them like the rest and has no semaphores
   * - ``r300_ring_start``
     - ``GA_ENHANCE`` ``0x3`` among the usual writes
     - the register reads ``0x3`` after start-up: bits 2 and 3 are set by the
       first write and cleared by this one
   * - ``r420_cp_errata_init``
     - ``CP_RESYNC_ADDR`` (``0x778``) and ``CP_RESYNC_DATA`` (``0x77c``), one
       packet at the head of the ring
     - stored, the address in its low 3 bits. AMD says the CP writes the data
       to that scratch register when the colour back ends finish a pulse pair;
       the model does not, and Linux never reads it back

Registers a client may write that the X1 and X2 lack: ``GB_Z_PEQ_CONFIG``
(``0x4028``), which Mesa writes 0, stored; ``RB3D_DISCARD_SRC_PIXEL_LTE_THRESHOLD``
and ``_GTE_THRESHOLD`` (``0x4ea0``, ``0x4ea4``), below; ``US_CODE_BANK``
(``0x46b8``), ``US_CODE_EXT`` (``0x46bc``) and ``US_ALU_EXT_ADDR_0`` to
``_63`` (``0x4ac0`` to ``0x4bbc``), below. Linux lets the 66 from ``US_CODE_BANK``
on through on an R420 only. The kernel-only registers are the same on every
chip.

**Vertex program.** Mesa pads a vertex program shorter than four instructions
with NOPs on the R300 and R350 (``VAP_PVS_CODE_CNTL_0`` ``0x00300000`` for the
two-instruction pass-through) and does not on the R420 (``0x00100000``). The
engine runs a program of any length from one instruction, so both give the same
pixels. ``VAP_CNTL`` bits 11:8 count the vertex engines,
4 on an R350 and 6 on an R420 (``0x0030045a`` and ``0x0030065a``); the field
is stored and has no effect, since the engines change only speed.

**Fragment code.** An R300 holds at most 64 ALU and 32 texture instructions,
four nodes and 32 temporaries. The R420 reaches 512 ALU instructions, 512
texture instructions and 64 temporaries through a bank register: the same 64
ALU and 32 texture register slots address different instructions according to
``US_CODE_BANK``.

.. list-table::
   :header-rows: 1

   * - Register
     - Bits
     - Meaning, as Mesa writes and reads it
   * - ``US_CODE_BANK`` (``0x46b8``)
     - 3:0
     - bank *b* selects ALU instructions 64*b* to 64*b* + 63 and texture
       instructions 32*b* to 32*b* + 31
   * -
     - 4
     - the R390 mode: 512 ALU instructions and 64 temporaries. Mesa writes it for
       a program of more than 64 ALU or 32 texture instructions or one that
       uses 32 or more temporaries, and ends every program with ``0x10`` or ``0``
   * - ``US_CODE_EXT`` (``0x46bc``)
     - 2:0, 5:3
     - bits 8:6 of the program's ALU offset and end
   * -
     - 8:6 to 29:27
     - bits 8:6 of the ALU start and size of each of the four nodes, three bits
       each, start first (``START0`` at 8:6, ``SIZE0`` at 11:9, up to ``SIZE3``
       at 29:27)
   * - ``US_CODE_ADDR_0`` to ``_3``
     - 27:24, 31:28
     - the high four bits of the texture start and size, above the R300's 5-bit
       fields at 16:12 and 21:17
   * - ``US_CODE_OFFSET``
     - 27:24, 31:28
     - the high bits of the texture offset and end
   * - ``US_ALU_EXT_ADDR_n`` (``0x4ac0 + 4n``)
     - 0 to 7
     - bit 5 of the temporary index of colour sources 0 to 2 (bits 0 to 2), of
       the colour destination (bit 3), of alpha sources 0 to 2 (bits 4 to 6)
       and of the alpha destination (bit 7); used only in the R390 mode
   * - ``US_TEX_INST_n``
     - 19, 20
     - bit 5 of the source and destination temporary

An instruction numbered *i* of the program is in bank ``i >> 6``, slot
``i & 63`` for ALU and bank ``i >> 5``, slot ``i & 31`` for texture. A node's ALU
start and size (the size is the count minus one) are nine bits, the low six in
``US_CODE_ADDR`` and the high three in ``US_CODE_EXT``. The engine stores the
instruction words by bank and a draw decodes the program from the store, as the
registers describe it. Texture banks 0 to 15 and ALU banks 0 to 7 are kept; an
ALU write in a bank above 7, which Mesa never makes, is dropped. A
read of an instruction register gives the last word written to it in any bank
(an *approximation*; what it gives on the chip is *unknown*).

The one-node example the page checks, 130 ALU and 40 texture instructions:
``US_CONFIG`` ``0x8``, ``US_CODE_OFFSET`` ``0x001c0040``, ``US_CODE_EXT``
``0x10000010``, ``US_CODE_ADDR_3`` ``0x104e0040`` (``0x100e0040`` without
``RGBA_OUT``), then ``US_CODE_BANK`` ``0x10``, ``0x11``, ``0x12`` and ``0x10``
around the 64, 64 and 2 ALU words and the 32 and 8 texture words. A program
of 80 ALU instructions has ``US_CODE_OFFSET`` ``0x000003c0``, ``US_CODE_EXT``
``0x08000008`` and banks ``0x10``, ``0x11``, ``0x10``. With the R390 mode off
Mesa still writes ``US_CODE_EXT`` and ``US_CODE_BANK`` as 0 before every
program, because Mesa's own comment says the extension register "appears to
affect shaders even if r390_mode is disabled": a zero register is not an absent
one. The model decodes ``US_CODE_EXT`` whatever the mode and the extra
address words only in the R390 mode.

Which ``US_CODE_EXT`` group the chip pairs with a ``US_CODE_ADDR`` slot for a
program of two or three nodes is *unknown*. Mesa stores node *n* of a program
of *last* + 1 nodes in slot ``3 - last + n`` but writes its start and size
bits in group ``3 - n``. The model decodes that way (Mesa's pairing, an
*approximation*): the same as pairing slot and group by number for one node and
for any program whose starts and sizes are all below 64, and different above
that, where the model runs the program as Mesa meant it. The vectors the tests
check are what Mesa's emitter writes for nine programs of one to four nodes (a
*software expectation*, taken from Mesa 26.2.4's emitter and not run on a
chip); the pairing is one function in the decoder, so the other reading is a
one-line change. Mesa's register dump reads the fields back the same way, but it
was added with the emitter and is no independent check. Mesa masks the high
texture bits with ``0x15``, not ``0xf``, so a texture start or size of 64 to 127
or 192 to 511 reaches the register wrong. Whether that is Mesa's error or the
chip's layout is *unknown*; the model decodes the four bits as written, nine
bits in all (*inferred* from the register's field widths and the 512-instruction
limit), so a guest that writes ``0x004a0000`` gets 6 texture instructions and
``0x204a0000`` gets 70.

Fragment arithmetic is exact-then-truncated in 24-bit words (sign, 7-bit
exponent with bias 63, 16 mantissa bits; the constant registers' layout and
Mesa's packer fix the widths and the bias, a *software expectation*). Every
result is the exact one cut toward zero, a multiply-add truncates its product
before the add, and there are no infinities, NaNs or denormals: overflow
saturates, underflow flushes, an input NaN is zero. All of that is an
*approximation*. Against what was measured on an R300 (published by others,
*observed*; no R350 or R420 is measured): an add is truncated as the R300's is;
a subtract has no guard bit on the R300 (error up to one unit in the last
place either way) and exact-then-truncate hides that case; a multiply
overshoots the exact value by up to an eighth of a unit and the model never
does. The reciprocal is exactly truncated, so a divide (reciprocal then
multiply) has errors from 0 down to about -2.9 units on random operands and
never below -3, measured on the model; the R300's measured range is -2.869 to
0.094. How a multiply-add rounds, what the special values do and how accurate
the other special functions are on an R3xx or R420 are *unknown*. A zero times
anything is zero,
*inferred* from the legacy multiply rule; the sign of that zero is *unknown*
and the model gives it the product's sign. The tests pin the model's choice at
the cases that tell the alternatives apart (a multiply-add whose product
loses its last bit, the divide's error range); a model that wanted the R300's exact ranges would have to add the
overshoot and the dropped guard bit, and no source gives their mechanism.

A long banked program shows how small that is: over 100 dependent steps of a
banked Mesa program (275 ALU instructions) the red output is 0.447369 against
0.447375 from a double-precision recurrence, 0.0015 of 255 out, and about 0.001
of 255 over 20 steps; the 8-bit pixel is the host's. What the chip rounds to is
*unknown*.

The texture unit's instruction words and the fragment arithmetic are the same
on every chip, and the R390 mode changes none of it.

**Limits.** Mesa's R420 limits are 512 ALU, 512 texture instructions, 64
temporaries, four nodes and 4021 pixels for a render target, a point and a line
(2560 on an R300 or R350), with a 2048-pixel texture and 16 texture units on
both. 4021 is the point-size clamp that goes into ``GA_POINT_MINMAX``, whose
maximum is ``0x5e3e`` in bits 31:16 (``trunc(4021 * 6)``; ``0x3c00`` for 2560).
The engine enforces no 2560 or 4021: it takes ``GA_POINT_MINMAX`` as written
and a surface of any size the board's memory holds.

**Discard thresholds.** ``RB3D_BLENDCNTL`` bits 5:3 (``DISCARD_SRC_PIXELS``)
modes 1 to 3 drop a source pixel whose alpha, colour or both equal 0, and modes
4 to 6 one that equals 1. The R5xx guide words the same modes as comparisons
against two registers, one byte a channel (7:0 blue, 15:8 green, 23:16 red,
31:24 alpha): at or below ``RB3D_DISCARD_SRC_PIXEL_LTE_THRESHOLD`` (reset 0) for
1 to 3 and at or above ``_GTE_THRESHOLD`` (reset ``0xffffffff``) for 4 to 6
(:src:`amd-r5xx-acceleration-1.5 pp. 163-164`). The X3 compares against them;
with their reset values that is the equality the X1 and X2 test, and Mesa's
``0x01010101`` and ``0xfefefefe`` widen it to 0 or 1 and 254 or 255. That the
R420 follows the R5xx wording is *inferred* from Mesa writing the registers on
it.

**Tiling.** The pipe count enters no colour, depth or texture address: the
layouts depend on the format, the pitch, the tile bits and the 2 KiB macro tile
(:ref:`sgi-ati-r300-tiled-3d`), so the surfaces are the R350's, *inferred* for
silicon. It changes the Hi-Z, Z-mask and colour-mask tables, which the model
does not have, and AMD says the R420 introduced another order for 4x
multisample colour buffers (:src:`amd-r5xx-acceleration-1.5 p. 141`), which the
model does not draw. Occlusion queries are refused as before; Mesa selects each
of the four pipes through ``SU_REG_DEST`` bit *n* to read its own count.

**Probe.** ``r420_init`` accepts an AtomBIOS and does not call
``r100_vga_render_disable``, so the posted text mode stays after the probe, and a
guest finds the card's VGA text window enabled. It never reads ``0xf5c`` (the
AGP status mirror) and no code on its path calls ``MC_IND_INDEX`` or
``_DATA``, which the model keeps as 64 stored entries. The card's AGP status at
capability offset 4 is the same ``0xff00021b`` the other products report: the
PROM needs bits 3 and 1, and the word is *inferred* from a public R420 capture
(the vendor driver's printed ``0x7d00023a`` is the bridge's word, not the
chip's). A Prism board's own value is *unknown*.

.. _sgi-ati-r300-2d:

2D engine
=========

The model runs the two operations Linux's X driver asks of the 2D engine, the
solid fill and the screen-to-screen copy, for every product
(``rust/ati-r300/src/twod.rs``), with ``x-gpu=off`` only
(:ref:`sgi-ati-r300-gpu`). The sources are Linux's ``radeon_reg.h`` and
``r100.c`` (:src:`linux a79543c10b20 drivers/gpu/drm/radeon/radeon_reg.h`,
:src:`linux a79543c10b20 drivers/gpu/drm/radeon/r100.c`), the EXA code of
xf86-video-ati (``src/radeon_exa_funcs.c`` at ``f317c8908e87``,
https://gitlab.freedesktop.org/xorg/driver/xf86-video-ati) and QEMU's model of
the earlier Rage 128 and R100 (``hw/display/ati.c``). All are read as software;
nothing was run or measured on an R300-family chip. A launch joins the command
stream's queue, so 2D and 3D stores land in stream order, an *approximation* of
the chip's two engines and its ``WAIT_UNTIL``.

The ``BITBLT_MULTI`` packet (header ``0xc0009b00`` with the body's dwords less
one in bits 29:16), which the kernel uses to move buffers, carries the GUI
control word; a source pitch-offset word if its bit 0 is set and a destination
one if bit 1; a source scissor dword if bit 2 and two destination scissor dwords
if bit 3; the brush's colour for a solid brush; then a source, a destination and
a size for each rectangle, x in the high half and the width in bits 29:16
(:src:`amd-r5xx-acceleration-1.5 6.2.2`,
*established*).
It copies from the top left, left to right and top to bottom, whatever
``DP_CNTL`` holds (:re:`voyager devices/display/engine-2d.md#bitblt_multi @e78d84480bbe;
inferred; software`). Another brush, a rectangle past the source scissor, which
a chip would clip in a way no source gives, and a list that is not whole are
refused.

The 2D register set is the R100's
(:re:`voyager devices/display/engine-2d.md#what-differs-from-the-r100-register-set
@e78d84480bbe; software expectation; software`). Its reset values are *unknown* and the
model starts them at zero, an *approximation*; what a driver writes at start-up
is not a reset value. ``RBBM_SOFT_RESET`` of the CP leaves them.
``RBBM_STATUS`` bits 6:0 count the free FIFO entries, drivers wait for at least
64, and the model always reads 64 (``0x40`` when idle;
:re:`voyager devices/display/engine-2d.md#status-while-the-engine-runs
@e78d84480bbe; inferred; software`).

A store to either size register launches, with the registers as they then are:

.. list-table::
   :header-rows: 1
   :widths: 24 10 46 20

   * - Register
     - Offset
     - What the model does
     - Rating
   * - ``DP_GUI_MASTER_CNTL``
     - ``0x146c``
     - Bits 1 and 0 take the destination and source from their own registers;
       a clear one loads that side's offset, pitch and tiling from
       ``DEFAULT_PITCH_OFFSET`` when this word is written (*inferred*,
       :re:`voyager devices/display/engine-2d.md#split-offset-and-pitch-registers
       @30c5794386be; inferred; software`); bit 3 takes the ``SC_*`` rectangle,
       else the default one; bits 7:4 the brush (13, solid colour); bits 11:8
       the type (2 8-bit, 3 1555, 4 565, 6 32-bit); bits 13:12 and 26:24 the
       source (3 and 2: pixels from memory); bits 23:16 the ROP3 code; bit 28
       set turns colour compare off; bit 30 ignores the write mask
     - *software expectation*
   * - ``DST_PITCH_OFFSET``, ``SRC_PITCH_OFFSET``, ``DEFAULT_PITCH_OFFSET``
     - ``0x142c``, ``0x1428``, ``0x16e0``
     - Bits 21:0 the card address in KiB, bits 29:22 the pitch in 64-byte
       units, bit 30 macro tiled, bit 31 micro tiled. A card address in board
       memory or in the AGP window (:ref:`sgi-ati-r300-gtt`)
     - *software expectation*
   * - Macro and micro tile layouts
     -
     - One address function, the colour buffer's (:ref:`sgi-ati-r300-tiled-3d`),
       serves 2D sources and destinations, a micro-tiled source included:
       IRIX and Prism ``fglrx`` read a tiled screen back through one. A 16-bit
       surface with the micro bit takes the 8 by 2 block; whether the chip
       takes that or 4 by 4 is *unknown*
     - :re:`voyager devices/display/engine-2d.md#tiling
       @30c5794386be; inferred; software`
   * - ``DST_OFFSET``, ``DST_PITCH``, ``SRC_OFFSET``, ``SRC_PITCH``
     - ``0x1404``, ``0x1408``, ``0x15ac``, ``0x15b0``
     - The same card address and the pitch in bytes, the last write winning;
       tiling is left alone. ``DP_CNTL`` bits 4:3 (macro, micro) set the tile
       mode of both surfaces, and a later pitch-offset word replaces its own
       side's. The bits are named for the destination only, so applying them
       to the source is an *approximation*: drivers also write the mode to
       ``0x1700``, and a chip that tiles a split source from that alone would
       read a tiled source differently
     - :re:`voyager devices/display/engine-2d.md#split-offset-and-pitch-registers
       @30c5794386be; inferred; software`
   * - (unnamed)
     - ``0x1700``
     - Role *unknown*. ``fglrx`` writes the ``DP_CNTL`` tile mode to it on a
       tiled screen. A store is kept and logged, and has no effect
     - :re:`voyager devices/display/engine-2d.md#split-offset-and-pitch-registers
       @30c5794386be; inferred; software`
   * - ``DP_BRUSH_FRGD_CLR``
     - ``0x147c``
     - The pattern of a solid brush
     - *software expectation*
   * - ``DP_WRITE_MASK``
     - ``0x16cc``
     - A set bit takes the result, a clear one keeps the destination
     - *software expectation*
   * - ``DP_CNTL``
     - ``0x16c0``
     - Bit 0 left to right, bit 1 top to bottom. A clear bit means the
       coordinate given is the rectangle's far edge
     - *software expectation*
   * - ``DST_Y_X``, ``SRC_Y_X``
     - ``0x1438``, ``0x1434``
     - x in bits 13:0, y in bits 29:16, each signed. A negative scissor edge is
       sign and magnitude, the sign in bit 15 or 31
     - :re:`voyager devices/display/engine-2d.md#coordinates-and-scissors
       @e78d84480bbe; inferred; software`
   * - ``DST_HEIGHT_WIDTH``, ``DST_WIDTH_HEIGHT``
     - ``0x143c``, ``0x1598``
     - The size, the first named in the high half; the store launches
     - *software expectation*
   * - ``DEFAULT_SC_BOTTOM_RIGHT``, ``SC_TOP_LEFT``, ``SC_BOTTOM_RIGHT``
     - ``0x16e8``, ``0x16ec``, ``0x16f0``
     - A scissor with x in the low half and y in the high. The left and top
       edges are drawn, the right and bottom ones are not
     - :re:`voyager devices/display/engine-2d.md#coordinates-and-scissors
       @e78d84480bbe; inferred; software`
   * - ``DP_BRUSH_BKGD_CLR``, ``DP_SRC_FRGD_CLR``, ``DP_SRC_BKGD_CLR``
     - ``0x1478``, ``0x15d8``, ``0x15dc``
     - Stored, no effect: only monochrome expansion reads them
     - *approximation*

The raster operation is the usual three-operand code, bit ``p << 2 | s << 1 | d``
of which is the result for those pattern, source and destination bits
(``radeon_reg.h``'s ``RADEON_ROP3_*`` names, *software expectation*). The
driver's uploads and downloads are copies between a buffer in the AGP window and
the frame buffer (``RADEONBlitChunk``), so they need no register of their own;
EXA on this chip does not use the ``HOST_DATA`` registers, a *software
expectation*. ``RBBM_STATUS`` and ``WAIT_UNTIL`` count a queued 2D operation as
they count a draw, an *approximation*.

Limits, each an *approximation*:

- A pattern brush other than the solid colour, a monochrome or host-data source,
  colour compare and the 24-bit and packed video types are refused with a note.
- The other 2D packets and launch registers are not modelled; the command
  processor refuses the packets.
- An overlapping copy moves one pixel at a time in the programmed direction, so
  the wrong direction smears (:re:`voyager devices/display/engine-2d.md#copy-direction
  @e78d84480bbe; inferred; software`). How many pixels the chip buffers is
  *unknown*.
- A rectangle holding more bytes than the board has memory is refused, and one
  that runs past memory stops there.
- No 2D register has a known reset value; the model starts them at zero, which
  leaves the write mask and the scissor closed until a driver sets them.
- The destination cache controls (``0x1714``, ``0x342c``) store: there is no
  cache.

.. _sgi-ati-r300-display:

Scan-out
========

Two heads read their CRTC registers (geometry, offset, pitch, the pixel format
and the 8-bit palette) and compose the buffer in frame-buffer memory into a
console each, as ``0x00RRGGBB`` words, in 8-bit palettised, 15-bit, 16-bit,
24-bit and 32-bit formats. The picture is built when the console refreshes, not
at a retrace, after the refresh has run queued draws for at most 2 ms of host
time; the rest run from the pump, so the picture can lag a large draw. A head
the guest switches off keeps showing its last picture. Flip, stereo and the overlay, TV and panel
registers are stored without effect; the cases below are refused by name, with
the ``CRTC_OFFSET_CNTL`` value in the note.

What a host viewer lists is the model's choice of presentation, not the chip's
behaviour. Head 1's console has no mode, and sends no frame, until the guest
first enables ``CRTC_GEN_CNTL`` with a mode the scan-out takes. Head 2's
console is not created until the guest first enables ``CRTC2_GEN_CNTL``, so an
output the guest never uses is not listed, and a ``screendump`` of it (``head``
1) fails until then. A viewer that connects just after that first enable may
receive head 2 after its handshake, as a head added while it is connected.
Setting a first mode is not a console refresh: it loads no VGA palette into the
chip. The VGA palette reaches the chip only when a viewer samples a head that
has a mode, an *approximation*: until then ``PALETTE_DATA`` reads show the chip
palette unchanged. Both consoles stay once created, through a device reset too;
after a migration head 2's exists only if ``CRTC2_GEN_CNTL`` was enabled.

The cursor image is not drawn into the picture, an *approximation*. While
``CRTC_CUR_EN`` (bit 16 of ``CRTC_GEN_CNTL`` and ``CRTC2_GEN_CNTL``) is set,
the shell gives a viewer the image's top-left corner as the guest cursor:
``CUR_HORZ_VERT_POSN`` less ``CUR_HORZ_VERT_OFF`` (``0x264`` and ``0x268``,
``0x364`` and ``0x368``), x in bits 30:16 and y in bits 15:0 of each. The
layout is Linux's radeon driver's (*software expectation*) and the IRIX X
module writes the same registers (:re:`voyager
devices/display/bit-layouts.md#bit-layouts @2c6e2008f01d; inferred; software`);
the field widths are *inferred*. With the cursor disabled the viewer is told
there is none.

Each running head (``CRTC_GEN_CNTL`` bit 25, ``0x50`` and ``0x3f8``) keeps time
for the registers the Onyx4 diagnostics poll: bit 0 of ``CRTC_STATUS`` and
``CRTC2_STATUS`` (``0x5c``, ``0x3fc``) is set from the first blank line to the
end of the frame, and ``CRTC_VLINE_CRNT_VLINE`` and its head 2 twin (``0x210``,
``0x310``) give the current line in bits 26:16 (Linux ``radeon_reg.h``, a
*software expectation*; the diagnostics need the bit to rise and fall in real
time, :src:`voyager a31c7fd software/diagnostics/olsg-sync-tests.md`).
The lines per frame and the shown lines come from the head's ``V_TOTAL_DISP``.
The console's refresh rate is the pixel clock over the clocks a frame. The
clocks are ``CRTC_H_TOTAL_DISP`` in 8s plus the low bits of ``HTOTAL_CNTL``,
times ``CRTC_V_TOTAL_DISP``. The clock is 27 MHz times the feedback divider of
the selected ``PPLL_DIV`` (head 2: ``P2PLL_DIV_0``), over the reference and
post dividers, a *software expectation* (:src:`linux b3b75d4f18c4
drivers/gpu/drm/radeon/radeon_legacy_crtc.c`). The 27 MHz reference is the
FireGL option ROMs' table value
(:re:`voyager software/ucode/option-roms.md#pll-info-slot-0x30
@2c6e2008f01d; inferred; software`). A head with no divider programmed
publishes no rate. Interlace, double scan and the PLL's clock source select
are not decoded, an *approximation*.

The frame period the guest sees in the line and frame counters and the
vertical-blank interrupt is fixed at 60 Hz and the phase is device time, not the
moment the head was enabled, an *approximation*: they do not read the pixel clock
from the PLL, and no source says the counter restarts at the enable. A stopped
head reads zero. A read of one of these registers, the frame counters
included, takes the device time at that read and runs nothing else. The bit
``CRTC_VBLANK_SAVE`` (bit 1) is not modelled.

A page flip in Linux's driver stores the new ``CRTC_OFFSET`` or ``CRTC2_OFFSET``
(``0x224``, ``0x324``) with bit 31 (``OFFSET_LOCK``, the update lock) set,
waits for bit 30 (``GUI_TRIG_OFFSET``, update pending) to read set, stores it
again with bit 31 clear, and treats the
flip as done once bit 30 reads clear (``linux-sn2`` ``eb5ca12536d3``,
``drivers/gpu/drm/radeon/r100.c`` lines 152 to 213 and ``radeon_reg.h`` lines
499 to 505), a *software expectation*; no AMD or voyager page held here defines
the two bits. The model sets
bit 30 on a store with the lock bit set, keeps it while the lock is held, and
clears it at the first blank line after the store that releases the lock,
*inferred* from the driver's comment that the double-buffered update happens
inside the vertical blank. A head that is stopped, or shows every line, reports
no pending update. The new offset shows at once, not at that blank line, an
*approximation*. Without the flag the driver's wait for it ran to its 100 ms
poll limit, which took 2 to 3 seconds of guest time in a model run.

The vertical-blank interrupt of the same frame is in
:ref:`sgi-ati-r300-interrupts`; it needs a pump at each first blank line, which
the card asks the machine's virtual clock for, not the host's.

``0xd18`` and ``0xd1c`` hold the DAC's signature of the picture while
``DAC_CNTL`` (``0x58``) bits 19 and 20 are both set: blue in ``0xd18`` bits 9:0,
green in 25:16, red in ``0xd1c`` bits 9:0 and a control signature in 21:16, the
way the diagnostics read them (:src:`voyager a31c7fd
software/diagnostics/olsg-sync-tests.md`), a *software expectation*; clearing
bits 18 to 20 stops and clears it, and the registers read zero meanwhile. The
function is an *approximation*: the chip's polynomial and what it covers are
*unknown*, so each field is the low bits of a CRC-32 over that channel's bytes
of head 1's picture in raster order (the control field over all three). It
changes when the picture changes, which is all the diagnostics' swap and sync
tests compare between frames. It matches no value the chip gives, so the video
test, which compares against golden tables that nobody holds, cannot pass.
Interlaced mode is not modelled.

A macro-tiled surface is scanned out, for both heads: ``CRTC_OFFSET_CNTL`` bit 15
(macro tile) with bit 9 (X/Y start mode), and bit 13 for micro tiling too, as the
IRIX X server writes ``0x8e00`` (macro tile, micro-tile buffer disabled) and
``0xa600`` (both) for head 1 and ``0x8200`` and ``0xa200`` for head 2
(a *software expectation*: ``0x8e00`` was seen in a model run, the rest is
:src:`voyager a31c7fd devices/display/tiled-scanout.md`). The picture's top left
pixel is ``CRTC_TILE_X0_Y0`` (``0x350``, head 2 ``0x358``; x in bits 15:0, y in
31:16), the surface base is ``DISPLAY_BASE_ADDR`` plus ``CRTC_OFFSET`` and
the pitch is ``CRTC_PITCH`` in
units of 8 pixels. A macro tile is 2 KB, 8 by 8 micro blocks of 32 bytes; a pixel's
block inside the tile is the block's column and row bits XOR-mixed (using the
absolute column and row, so neighbouring tiles differ), micro blocks being one row
(micro linear) or 8 by 4, 8 by 2 and 4 by 2 pixels at 1, 2 and 4 bytes per pixel
(micro tiled). The formula and its worked examples are in the voyager page; the
tests check every example. The block sizes are *established* (AMD R5xx
acceleration guide, chapter 2, and Mesa's r300 texture alignment table). The
order is a *software expectation*: it is what the shipped IRIX GL driver's
software address routine computes (run in an emulator, both builds agreeing), and
that the display controller fetches in the same order is *inferred*. No capture
or silicon check exists. The micro-tile line buffer field (bits 11:10) has no
effect. The GPU pipeline composes the picture from its own copy of board memory
through the same formula, so both back ends show the same words.

These cases are refused by name, because no source says what the chip does: a
tile bit without macro tiling or without X/Y start mode, X/Y mode on a linear
surface, the right-eye bits, flip control and stereo; 24 bits per pixel with tiling
(the shipped routine has no case for it); micro tiling at 8 bits per pixel (AMD
lists only the 8 by 2 and 4 by 2 micro blocks as display-supported, so the 8 by 4
and the square 4 by 4 forms are not scanned out); a pitch that is not a whole number of
tiles; a pan origin that puts the line past the pitch; and a base with its low
11 bits set. R350 and pipe-count effects on the order are *unknown*, as is
panning past the bottom of the surface beyond what the board memory check
catches, the width of the origin fields, the square 16-bit micro tile, and
pitches past 4095 pixels (the GL driver's routine wraps there at 32 bits per
pixel, which says nothing about the chip).

.. _sgi-ati-r300-aperture:

The CPU's view of tiled surfaces
--------------------------------

``SURFACE_CNTL`` (``0xb00``) bit 8 (``SURF_TRANSLATION_DIS``, *established* as a
name) switches the surface registers off. Otherwise a CPU access through BAR 0
that falls in a surface (lower bound ``0xb04`` plus ``0x10`` a surface, upper
bound ``+4``, info ``+8``) is laid out as the surface says, so the CPU sees a
linear surface while memory, and so the scan-out, holds it tiled. The IRIX X
server draws its login screen this way: it sets surface 0 to the front buffer
with info ``0x10280`` (macro tile in bits 17:16, a 5120-byte pitch as 640 units
of 8 bytes, as ``r100_set_surface_reg`` in Linux computes it for an R300). The
screen was scrambled while the model kept such stores linear under a tiled
scan-out (seen in a model run, by undoing the tiling in a screendump).
That the surface registers tile the aperture is a *software expectation*
(``radeon_reg.h`` and ``r100.c``: Linux uses them so a CPU mapping of a tiled
buffer is linear); that the chip's tiling is the scan-out's order is *inferred*.

The model does macro tiling, micro linear, by the voyager formula with the
pitch in bytes (a byte column in place of a pixel column, which the page gives
for every pixel size). Only the pages of macro-tiled surfaces are trapped and
sent through the engine; the rest of BAR 0 is the board memory itself, as fast
as RAM. The rules, with their ratings:

- The upper bound is inclusive: *software expectation* (Linux writes the offset
  plus the size minus one). How coarsely the chip compares bounds is *unknown*:
  the IRIX server's upper bounds end in ``0xc00`` and ``0x800``, so a compare
  exact to the byte leaves up to 2 KB at the end of a surface linear.
- The first matching surface wins, the tile origin is the lower bound, and the
  pitch field is the low 16 bits of the info word: *inferred*.
- A surface with a zero pitch, or a lower bound above the upper bound, does
  nothing: *inferred* (Linux says a zero pitch disables tiling only for the
  chips before the R200).
- A surface with only byte-swap bits counts like any other and, being first,
  shadows a later surface on its range: *software expectation* for the surface
  (Linux gives any buffer with tiling flags, swap-only ones included, a
  surface), *inferred* for the shadowing.

A surface with micro tiling, or a pitch that is not whole 256-byte tiles, stays
linear with a note (*unknown*). So does the byte swap of the info word (bits
23:20, which Linux sets for a big-endian host): it is noted and not applied
(*unknown*), as for the aperture swap bits of ``SURFACE_CNTL`` (below). Each note
is made once for a surface and info word. The 3D engine draws into tiled colour
and depth buffers through the same address function
(:ref:`sgi-ati-r300-tiled-3d`).

.. _sgi-ati-r300-rom:

Option ROM
==========

The shell serves the file named by ``romfile`` through the expansion ROM BAR,
and with no file the BAR is absent; the ``ati-r300/romfile`` qtest reads a
test image back through it. The ROM touches the legacy VGA ports and
aperture (:ref:`sgi-ati-r300-vga`) and registers no definition names
(:ref:`sgi-ati-r300-registers`). The model replays the init and the mode 0x107
set (1280 by 1024 at 8 bits per pixel, linear, 160 characters of pitch) the
FireGL ROM programs through those, and the head shows that mode. A ROM image
is never part of QEMU: pass it as ``-global ati-r300.romfile=PATH``.

.. _sgi-ati-r300-reset:

Reset and migration
===================

A device reset quiesces the engine, returns every register to its reset value
and restarts the stream. The engine's state is saved as a blob in the device's
migration stream, with the frame buffer as RAM, after a quiesce.

.. _sgi-ati-r300-gpu:

GPU mode
========

The model refuses ``x-gpu=on`` at realize (:ref:`sgi-ati-r300-properties`)
unless the qtest-only ``x-test-gpu=on`` is also set. This section is the contract of the mode, and no run of the model is evidence
for it.

Only part of the mode is built. Under ``x-test-gpu=on`` these draws run on the
GPU: points, point sprites, lines, triangles, quads and polygons. A draw the model cannot take from the register state, such as one
with a LODBIAS lookup of a mipmapped texture, is refused on both engines: it is
logged as "R300: draw refused: <why>" and nothing is drawn. A draw the CPU
engine does and the GPU pipeline does not is a device fault.
Neither is drawn on the CPU instead. Texture lookups, mipmaps included, run
from board or system memory; a texture past the end of board memory or of the
AGP window, and one the draw writes over, are device faults. The vertex program,
setup, rasterization, the fragment program and the ROP run on the GPU, and draws
are batched: a fence or interrupt goes out when the batch before it has run, and
the host waits for a batch only when the CPU reaches drawn memory, for a
picture, around a draw that reaches system memory
(:ref:`sgi-ati-r300-gtt-gpu`), and at a save, VM stop or reset. Draw counts and
notes arrive when the batch retires, as does the fault for buffers or textures
that share pages with what the draw stores, whose pixels past the shared row are
not drawn.

What a draw stores stays in the GPU's copy of board memory until the guest's
copy is needed. A CPU access anywhere a draw's scissor and surfaces let it
store brings all drawn words back to BAR 0 first, so guest stores elsewhere
survive.
Vertex and index arrays are read by bus DMA on both engines, not from board
memory.

With ``x-gpu=on`` every graphics stage runs on the host's GPU: vertex fetch and
the vertex program, assembly, clip, setup and raster, the fragment program and
texture lookups, the depth, stencil and alpha tests, blending, the stores, the
clears and the scan-out conversion. The command processor stays on the host.
There is no hybrid and no fallback: the CPU never draws. ``x-gpu=off`` keeps
the CPU engine, which defines what both draw.

The 2D engine is not supported in this mode until it has GPU kernels: a launch
is a device fault (``a_2d_operation_on_a_resident_back_end_faults_and_stores_nothing``
and the qtest ``ati-r300/gpu-2d-faults``). The raster and colour rules are
the ones this page rates for the CPU engine.

Terms used below:

- A **batch** is the draws the host submits to the GPU together, and the
  **batch fence** is the GPU's signal that they have finished. A batch
  **retires** when its batch fence has signalled and its effects on the guest
  have been applied.
- A **guest fence** is what a driver puts in the stream to learn of completion:
  a ``SCRATCH_REG`` write packet, its write-back to system memory and the
  software interrupt (``GEN_INT_STATUS``).
- The engine is **idle** when ``RBBM_STATUS`` bit 31 (``GUI_ACTIVE``,
  :re:`voyager devices/display/registers.md#register-rbbm_status
  @2c6e2008f01d; software expectation; software`) and bit 16
  (``CP_CMDSTRM_BUSY``, :re:`voyager
  devices/display/registers.md#register-rbbm_status @2c6e2008f01d; inferred;
  software`) are both clear. Which blocks each bit covers is an
  *approximation*, as on the CPU engine.

The contract is that a read of ``RBBM_STATUS`` never waits: while a batch is in
flight it returns at once with ``GUI_ACTIVE`` set (*software expectation*:
``radeon``'s lockup check reads the register first and takes a clear
``GUI_ACTIVE`` for an idle chip,
:src:`linux eb5ca12536d3 drivers/gpu/drm/radeon/r100.c`). That check gives a
busy chip 10 s (:src:`linux eb5ca12536d3
drivers/gpu/drm/radeon/radeon_drv.c`) and then resets it.

A read of a status, scratch or CRTC timing register never waits for the GPU. The DAC
signature registers, which sign the finished picture, do. A batch gathers draws
while the one before it runs and is submitted when that one retires, or earlier
at 256 draws, at 256 MiB of its buffers or at 2\ :sup:`30` primitive-pixels, a
primitive counted as the draw's whole clip box. Each pixel counts once for every
32 fragment instructions, a filtered or mipmapped texture lookup counting as
four. A single draw past that last bound is cut into submissions of its own, its
primitives in order, made as earlier ones retire; a part holds at least one
primitive. The pixel bound is an *approximation* sized from an RTX 4090: there 31
trilinear lookups and an ALU instruction took 5.4 s for 2\ :sup:`27` fragments,
about 11 s for a full submission of them. A much slower GPU has less margin
against the 30 s wait. With four batches submitted the command processor holds the
next draw and reads busy until one retires
(``a_device_with_no_room_holds_the_draw_and_the_stream``). The bounds are the
model's own.

The claim is that between draws the two modes leave the same board memory and
system memory, the same notes and the same draw and fragment counts, apart from
the differences under `Resets`_ and :ref:`sgi-ati-r300-gtt-gpu`. It holds only
on the sets that the comparisons with the CPU engine run, all in
``rust/ati-r300/gpu-parity/tests/``. A software adapter runs a sample of some.

- ``vertex.rs``, vertex fetch and the vertex program:
  ``random_programs_match_the_cpu``, ``full_length_programs_match_the_cpu``,
  ``math_and_compare_edges_match_the_cpu``,
  ``the_unit_test_programs_match_the_cpu``,
  ``every_vertex_call_of_the_acceptance_scenes_matches_the_cpu``,
  ``the_mesa_and_linux_stream_programs_match_the_cpu``,
  ``fetch_matches_the_cpu_from_arrays_and_immediate_data`` and
  ``sequential_ids_and_output_records_match_the_cpu``.
- ``fragment.rs`` and ``fp24.rs``, the fp24 library:
  ``fp24_loop_ops_match_the_cpu_on_every_word``,
  ``fp24_unary_ops_match_the_cpu_on_every_word``,
  ``fp24_binary_ops_match_the_cpu_on_sampled_pairs`` and
  ``fp24_mutants_are_caught``. ``points.rs`` runs whole fragment programs.
- ``rop.rs``, the depth, stencil and alpha tests, blending, stores and fills:
  ``every_depth_function_at_both_widths``,
  ``depth_rounds_as_the_cpu_does``,
  ``every_stencil_function_and_operation_over_every_stored_value``,
  ``every_alpha_function_over_every_value_and_reference``,
  ``every_blend_function_and_factor_pair_over_every_channel_pair``,
  ``separate_alpha_and_the_discards_over_random_channels``,
  ``every_fp24_word_converts_to_the_cpu_lane``,
  ``random_states_leave_the_board_and_counters_the_cpu_leaves``,
  ``fills_match_the_cpu_and_a_clear_is_timed``,
  ``pixels_that_share_a_word_share_a_tile`` and
  ``draws_a_tile_walk_cannot_order_are_refused``.
- ``points.rs``, point draws:
  ``point_draws_leave_the_board_and_counters_the_cpu_leaves``,
  ``a_resident_engine_draws_points_as_the_cpu_engine_does``,
  ``a_resident_engine_sets_points_up_as_the_cpu_engine_does``,
  ``a_resident_back_end_bounds_the_expanded_vertex_programs`` and
  ``a_run_keeps_each_draws_point_size``. Stuffed points are compared by
  ``a_resident_engine_textures_as_the_cpu_engine_does`` and, over Mesa's
  readback stream, by the engine crate's
  ``the_readback_blit_on_the_device_leaves_the_cpu_engines_board``.
- ``draws.rs``, triangle and line draws and runs of draws:
  ``a_resident_engine_draws_triangles_as_the_cpu_engine_does``,
  ``a_resident_engine_draws_lines_as_the_cpu_engine_does``,
  ``a_resident_engine_runs_r390_mode_programs_as_the_cpu_engine_does``,
  ``a_resident_engine_samples_into_a_temporary_above_31``,
  ``shared_edges_through_pixel_centres_are_drawn_once``,
  ``colours_round_as_the_engines_interpolation_does``,
  ``a_resident_engine_shades_gradients_as_the_cpu_engine_does``,
  ``a_resident_engine_tests_depth_and_stencil_as_the_cpu_engine_does``,
  ``depth_interpolates_to_the_bit_of_the_engine``,
  ``a_resident_engine_textures_as_the_cpu_engine_does``,
  ``merged_draws_keep_their_order_and_their_counts``,
  ``the_largest_draw_of_each_primitive_allocates_no_more_than_the_batch_counts_for_it``,
  ``every_triangle_on_the_sub_pixel_grid_is_drawn_as_the_cpu_engine_draws_it``,
  ``far_flung_screen_triangles_and_a_long_strip_match_the_cpu_engine``,
  ``a_resident_engine_faults_on_what_it_does_not_draw``,
  ``a_line_draw_the_engine_refuses_is_refused_not_faulted`` and, for system
  memory, ``surfaces_in_system_memory_are_drawn_as_the_cpu_engine_draws_them``,
  ``textures_in_system_memory_are_sampled_as_the_cpu_engine_samples_them``,
  ``a_z_unit_clear_fills_a_buffer_in_system_memory``,
  ``a_draw_samples_what_an_earlier_one_stored_in_system_memory``,
  ``an_invalid_entry_drops_the_accesses_it_covers_as_the_cpu_engine_does``,
  ``pages_a_draw_does_not_reach_are_not_read``,
  ``a_depth_hidden_fragment_over_an_invalid_page_latches_nothing`` and
  ``the_bridge_hears_one_refused_pixel_as_once_and_two_as_twice``.
- ``batching.rs``, batches on the device:
  ``a_batch_that_runs_delays_its_fence_and_no_register_read``,
  ``a_batch_that_never_ends_faults_after_the_timeout``,
  ``a_panic_on_the_waiter_thread_faults_the_device``,
  ``a_read_of_memory_a_batch_holds_gives_up_at_the_timeout``,
  ``a_draw_cut_to_the_work_bound_matches_the_cpu`` and
  ``a_cp_soft_reset_drops_the_parts_of_a_cut_draw_still_waiting``.
- ``compose.rs``, scan-out:
  ``compose_matches_the_cpu_on_every_format_and_tiling``.
- ``resident.rs``, board memory:
  ``a_whole_board_is_written_and_read_across_its_slices``.
- ``mutants.rs``, that the comparisons notice a wrong kernel:
  ``a_wrong_fragment_result_and_a_wrong_setup_edge_are_caught``.
- ``refusal.rs``:
  ``a_kernel_that_does_not_build_refuses_the_back_end_by_name``.
- ``textured_refusal.rs``:
  ``a_textured_kernel_that_does_not_build_faults_the_draw``.
- ``acceptance.rs``, the acceptance scenes, each drawn as the CPU engine draws
  it or faulting:
  ``every_scene_is_drawn_as_the_cpu_engine_draws_it_or_faults``.
- ``gpu_parity.rs``, the soft-float:
  ``soft_float_ops_match_on_gpu`` and
  ``fp32_floor_of_a_small_positive_is_plus_zero``.

Most compare one stage. ``points.rs`` and ``draws.rs`` run whole draws through
the engine, and the qtest ``ati-r300/gpu-drawn-reads`` runs a point draw. The
qtest ``sgi-prism/graphics/agp-surface-through-the-gart-gpu`` clears a buffer
through the TIOCA's GART, with every entry valid, with one not, and with the Z
test hiding the pixels of the invalid one.

Realize
-------

``x-gpu=on`` fails at realize, and never draws on the CPU instead, when:

- ``SGI_GPU=off`` is set in the environment: "x-gpu: the GPU back end is
  disabled (SGI_GPU=off)";
- no adapter opens;
- the only adapter is a software one (lavapipe, WARP) and
  ``SGI_GPU=software`` is not set. ``SGI_GPU=software`` opens a software
  adapter and only that;
- ``SGI_GPU`` holds any value other than ``software`` or ``off``; unset and
  empty select a hardware adapter;
- one of the kernels built at realize does not build on the adapter: "x-gpu: a
  GPU kernel does not build on this adapter: <reason>";
- board memory does not fit two storage bindings of the adapter's largest size
  (the lesser of ``maxStorageBufferBindingSize`` and ``maxBufferSize``), or
  cannot be allocated. With lavapipe's 128 MiB bindings the largest board is
  256 MiB.

Every cause of the adapter not opening reads "ati-r300: the engine could not be
built: <reason>". The qtest ``ati-r300/gpu-realize-refused`` checks that message
and the ``SGI_GPU=off`` one.

Realize waits for the kernels it builds, which depend on no guest program. Two
kinds are built later. The fragment kernels that sample textures, with and
without mipmaps, take seconds each and are compiled on a thread started at
realize (``a_resident_back_end_compiles_the_textured_kernels_unasked``). A draw
that needs one the thread has not built compiles its own, without waiting for it,
and the thread then starts no more; one that does not build is a device fault
in a running guest
(``a_textured_kernel_that_does_not_build_faults_the_draw``). A panic on the
thread fails the device, and the next draw faults
(``a_panic_on_the_compile_thread_fails_the_device``). Closing the device
waits for the kernel in hand
(``a_dropped_back_end_leaves_no_one_holding_the_device``). Vertex programs
compile no kernel: one interpreter, built at realize, runs each as data, and
the model keeps up to 64 expanded programs. No wgpu pipeline cache is kept: the
kernel set is fixed, and the shared device does not ask for
``PIPELINE_CACHE``. The kernel refusal is checked by
``a_kernel_that_does_not_build_refuses_the_back_end_by_name``
(``gpu-parity/tests/refusal.rs``) and by the qtest
``ati-r300/gpu-kernel-refused``, and a binding size too small for the board by
``a_whole_board_is_written_and_read_across_its_slices``. No test of this device
covers a software-only adapter or a board that does not fit.

Faults
------

Any draw the pipeline cannot do exactly as the CPU engine does is a device
fault. A fault that is known when the draw is read is raised then, before the
draw is queued; the others are raised when the batch retires or a wait ends. A
fault stops the engine and the VM, with run state ``internal-error``; the model
prints "ati-r300: <reason>; stopping the machine", and the reason says to
restart with ``x-gpu=off``. The causes include:

- a draw whose vertices, indices, triangle records or tile masks exceed the
  lesser of the adapter's ``maxStorageBufferBindingSize`` and
  ``maxBufferSize``;
- a textured fragment kernel that does not build, at the first draw that needs
  it;
- a draw whose texture memory overlaps a colour or depth buffer it writes, since
  the order of those reads and writes within a tile is not fixed;
- colour and depth surfaces whose pages overlap (the qtest
  ``ati-r300/gpu-draw-faults``);
- a draw that reaches more system memory than one storage binding holds
  (128 MiB on lavapipe), and a page the bus lets the host read but not write.
  Both are untested;
- any 2D engine launch;
- a lost device, a failed dispatch, or a batch or readback that takes more than
  30 seconds of host time
  (``a_batch_that_never_ends_faults_after_the_timeout`` and
  ``a_read_of_memory_a_batch_holds_gives_up_at_the_timeout``, with a shortened
  bound). The staging ring for uploads is the shared GPU crate's and waits up
  to 10 minutes.
- a panic on the thread that waits for batches
  (``a_panic_on_the_waiter_thread_faults_the_device``).

Two further limits are defensive checks that no guest can reach: a clipped
polygon of more than 16 corners (the seven clip planes leave at most 10) and a
rasteriser packet of more than 48 words. Both limits are an *approximation*, a
choice of the model; the seven planes are those of the CPU engine's clipper
(``rust/ati-r300/src/clip.rs``). Whether a guest can exceed the kernels' limit
of fragments for one pixel is *unknown*.
``draws_a_tile_walk_cannot_order_are_refused`` covers a depth buffer in the
colour buffer's rows, and ``a_resident_engine_faults_on_what_it_does_not_draw``
a texture the draw writes over or past board memory; the faults with no test
named here are untested.

A draw the CPU engine refuses with a note, such as one that needs a feature
under `Limits`_ or whose vertex fetch reaches no memory, is refused with the
same note and is not a fault.

Board memory and coherence
--------------------------

Board memory is one buffer on the host GPU, in up to two storage bindings, and
holds the authoritative copy.
The RAM behind BAR 0 is the copy the guest sees. Each card has its own buffer,
batches and batch fences; two cards' batches have no order between them.
Surfaces in system memory follow :ref:`sgi-ati-r300-gtt-gpu`.

- **Guest stores** to BAR 0 are collected at each doorbell, a guest write of
  ``CP_RB_WPTR`` however it arrives: the register BAR, ``MM_INDEX`` with
  ``MM_DATA``, or the I/O BAR. A packet in the ring that writes it is not a
  doorbell. Until the collect has run, the engine parses nothing new;
  work it consumed earlier can still retire and write back. A store made before
  a doorbell is seen by every draw that doorbell starts. A store made after it
  races the draw, and the guest orders the two with a guest fence.
- **A read while the collect is pending** does not wait. ``RBBM_STATUS`` bits
  31 and 16 and ``CP_STAT`` read busy when the doorbell added packets, and
  ``CP_RB_RPTR`` keeps its value: the ring reads as not drained until the
  command processor parses it. A CP soft reset, a device reset and a write of
  ``CP_RB_BASE`` end the wait for the collect.
- **Surfaces a draw writes** are owned by the GPU from the time the draw is
  queued. A guest read or write of one waits for the newest batch that writes
  it and those before, copies the surface back to BAR 0 and then completes the
  access (``a_read_of_drawn_memory_waits_only_for_the_batch_that_wrote_it``,
  against a test back end). The device has one queue, so the copy also runs
  behind every batch already submitted and the access lasts as long as those
  do: reading an earlier surface with a large draw in flight on another took
  19 to 46 ms against 3 ms with nothing behind it, on an RTX 4090.
- **Pictures.** The display, a screendump and the DAC signature registers
  (``0xd18`` and ``0xd1c``) show every finished draw. A guest store reaches the
  GPU's copy only at a collect. A console update, a screendump among them, runs
  a collect before it composes, so it shows every store made before it (the
  qtest ``ati-r300/gpu-screendump-collects``). The signature registers ask for
  no collect and show stores as of the last doorbell or console update, and a
  frame tap's picture is composed before the collect it asks for, so it shows
  them one retrace later. Each is an *approximation*: the qtests
  ``ati-r300/gpu-dac-crc-waits-for-a-collect`` and
  ``ati-r300/gpu-tap-is-a-retrace-behind`` fail if a store shows sooner or is
  still missing afterwards.
- **Fences wait for the trap.** When a draw adds pages to what the GPU owns,
  the model traps them, and QEMU only queues the flush of each vCPU's TLB. The
  command processor therefore parses no further packet, on a register write or
  a rebase of the ring either, until another collect has run, which waits for
  every vCPU to leave its translation block and take the flush. What it parsed
  before the draw is written back at once, so a register and its memory
  write-back change together. The qtests ``ati-r300/gpu-fence-waits-for-flush``,
  ``ati-r300/gpu-fence-ahead-of-a-trap``,
  ``ati-r300/gpu-fence-ahead-under-a-screendump`` and
  ``ati-r300/gpu-fence-behind-under-a-screendump`` check fences behind and ahead
  of a trapping draw. A CP soft reset ends the trap's hold early and drops the
  stream it held. A qtest runs no vCPU,
  so that the wait covers the flush is *inferred* from QEMU running each vCPU's
  queued work in order. The cost is one collect for each draw that widens the
  trap: median 0.33 ms, worst 10 ms, over 20 qtest runs on a loaded host with no
  vCPU (*observed*); its cost in a running guest is not measured. Under record
  or replay QEMU skips the wait, so a vCPU inside a translation block can see
  the fence before it takes the flush: an *approximation*, read from the code
  and untested.

A guest fence in the stream does not end a batch: the command processor goes on
parsing, and several draws can share one batch. The guest fence's effects are
applied when that batch retires, in stream order; until then ``SCRATCH_REG``
and ``GEN_INT_STATUS`` read the values of the last retired batch. Once the
command processor has parsed to the write pointer or stopped at a wait packet,
the host submits the batch as soon as none is in flight, so a guest fence
arrives without a further guest access
(``a_register_read_never_waits_and_a_fence_lands_when_its_batch_retires``).
A write of ``SCRATCH_ADDR`` or ``SCRATCH_UMSK`` starts a new group of deferred
effects. At 1024 groups the command processor stops parsing and the host submits
the open batch, until a batch retires, an *approximation*
(``scratch_moves_behind_a_draw_stop_parsing_at_a_bound_and_submit_it``). The host
also submits a batch once 262,144 dwords of stream have been parsed since its
first draw, so a stream that never goes dry still gets its fences, an
*approximation*
(``a_stream_that_never_goes_dry_still_gets_its_fences_out``).
``WAIT_FOR_IDLE`` and the wait-until packets stop the command processor, not
the host, until the batch retires. The host waits for a batch for an access to
a surface the GPU owns, a picture or signature request, a reset, a save
and a VM stop.

The write-back of a scratch register is a word in system memory, so a guest
load of it never waits: it changes when the batch retires. It goes where
``SCRATCH_ADDR`` and ``SCRATCH_UMSK`` pointed when the command processor parsed
the write, *inferred*: no source says when the chip reads them
(``a_fence_is_written_where_scratch_pointed_when_it_was_parsed``). A device fault stops
the write-backs and the software interrupt, since the draws behind a fence may
not have run. ``CP_RB_RPTR`` moves as the stream is parsed, so it can be ahead
of completion by the batches not yet retired. Linux's
``radeon`` reads it to size the free ring space and to detect a lockup
(*software expectation*,
:src:`linux eb5ca12536d3 drivers/gpu/drm/radeon/radeon_ring.c`); whether the
IRIX driver treats it as completion is *unknown*, and reading that driver's use
of it would settle it.

A DMA of a surface that reaches no memory is logged when its batch retires. The
bridge latches its error when the DMA is made, which is when the draw is read
or at the write-back; how the chip orders that error
against a guest fence is *unknown*.

The wait for the collect has engine tests
(``a_held_engine_parses_nothing_until_it_is_released`` and the others in
``rust/ati-r300/src/tests/gate.rs``, among them
``the_pump_alone_lands_a_fence_after_the_last_draw``), which run the CPU engine
with its collect gate on, as ``x-test-collect-gate=on`` sets it.

Resets
------

A 3D reset (``GA_SOFT_RESET`` of ``0x100`` or more, a *software expectation* as
under :ref:`sgi-ati-r300-cp`) touches no memory and retires nothing. The CPU
engine can be part way through a draw when it arrives: the pixels already drawn
stay and the rest of the draw is lost. The pipeline takes a draw whole, so it
finishes every draw it has read. A reset that arrives while a draw is
part-drawn is therefore cut short on the CPU engine and finished by the
pipeline, an *approximation*. A CP soft reset, which also drops the CPU engine's
part-drawn draw, differs in the same way. What a reset reaching the chip in the
middle of a draw leaves in memory is *unknown*.
``a_ga_soft_reset_drops_the_draw_in_flight_the_arrays_and_the_pipeline_state``
checks the CPU engine's half. The engine test
``a_reset_over_a_taken_draw_leaves_the_whole_draw`` checks the pipeline's: it
resets the resident engine between taking a draw of 120 triangles and waiting
for it, by each of the three resets, and compares board memory and the fragment
count with the draw run without one.

A CP soft reset, written directly or through ``MM_DATA``, or a device reset
first finishes what the stream has taken:
it waits for every draw the host has recorded, submitted or not, then writes
the ``SCRATCH_REG`` values and write-backs behind those draws and raises their
software interrupt, in order, including what a wait for idle held back. Then
the reset takes effect (``a_reset_writes_the_fences_of_the_draws_it_leaves``).
A device reset clears the interrupt with the registers. A draw the device has
no room for yet, the parts of a cut draw not yet recorded, and every fence
behind them are dropped, as is a draw the stream only reaches as the reset
passes a wait for idle. The CPU engine drops the rest of a part-drawn draw
and writes the same fences, so the two differ in that draw's pixels
(``a_cp_soft_reset_over_a_part_drawn_draw_writes_the_fence_behind_its_wait``).
A CP soft reset that the stream itself writes drops no fence and does not wait:
the draws ahead of it still run, and their write-backs and interrupts follow,
in order, when those draws retire
(``a_soft_reset_in_the_stream_keeps_the_fences_ahead_of_it``). All of this is an
*approximation*: no source says what a reset does to work the chip has accepted.
A device reset also copies every surface the GPU owns back to BAR 0, which waits
for the submitted work.

A device reset clears a device fault unless board memory has been lost. A draw
the pipeline refuses loses none, whether it is refused as it is taken or found
unfit as its batch retires: the reset copies home what the GPU drew, that draw's
other pixels included, and clears the fault
(``a_reset_clears_the_fault_of_a_refused_draw_and_brings_home_what_was_drawn``).
Memory is lost when the device fails, is lost, or does not finish in time, and
when the copy home fails, the one a reset makes after a fault included. Such a
fault stays through every later reset, so the machine stops again and cannot be
migrated
(``a_reset_keeps_the_fault_of_a_failed_resolve`` and
``a_reset_keeps_the_fault_of_a_draw_lost_before_a_failed_copy``, which check
the engine; no qtest drives the shell). A panic of the compile thread fails the device. A panic
in an engine call leaves the pipeline in an unknown state, so it loses memory
too (``a_reset_keeps_the_fault_of_a_panic_but_not_of_a_refusal``). The
model does not clear board memory on a reset. That it survives a soft reset on
the chip is *inferred* from the reset sequences, which reload no surface
(:src:`amd-r5xx-acceleration-1.5 10.2.1`); what a card's memory keeps across a
bus reset is *unknown*.

Device faults, hot unplug and migration
---------------------------------------

A VM stop retires everything and copies the surfaces the GPU owns back to BAR 0
before RAM is saved, and after a load or a restore all board memory is copied to
the GPU again. A hot unplug copies nothing back: board memory goes with the
device.

The saved stream is the CPU engine's, so a stream saved with the option on
loads with it off and the reverse; loading one saved with it on is untested.
With ``x-gpu=on`` a migration that has the ``postcopy-ram`` or
``background-snapshot`` capability fails at its start, since both follow guest
writes by page protection (the qtest ``ati-r300/gpu-migration-refused``, whose
second half needs a host kernel with userfaultfd write protection). A
destination with ``x-gpu=on`` refuses a postcopy when the source announces it,
while the source still runs the guest
(``ati-r300/gpu-incoming-postcopy-refused``, whose refusing half cannot run on a
host without userfaultfd).

After a device fault BAR 0 can hold an incomplete copy of board memory: it can
lack the unfinished batch and what was drawn into surfaces not yet copied back.
The model then blocks save, snapshot and migration with "the GPU faulted; board
memory is incomplete". A device reset that clears the fault (`Resets`_) lifts
the block. A fault raised while a migration is already running cannot add the
block, and the card refuses to save its state instead. The VM stop then copies
nothing back. The chip has no such state: it is an
*approximation* that follows from keeping board memory on the host GPU. The
qtest ``ati-r300/gpu-draw-faults`` checks the stop, the refusal and the reset.

.. _sgi-ati-r300-limits:

Model limits
============

- No x86 option ROM environment: the guest firmware runs the ROM, and the model
  supplies the card's side of its accesses. The card decodes the three BARs and
  the legacy VGA ports and aperture, and nothing else.
- The guest's display timing is a fixed 60 Hz frame from device time: no sync
  or hot-plug interrupt, and the vertical-blank interrupt only for an enabled
  event (:ref:`sgi-ati-r300-interrupts`).
- The 3D path is the subset above; the rest is refused, not emulated.
- ``RBBM_GUICNTL`` (``0x172c``) and ``ISYNC_CNTL`` (``0x1724``) are plain
  words that start at zero, an *approximation*: no source gives either a
  reset value, and IRIX writes ``ISYNC_CNTL`` without reading it first
  (:re:`voyager devices/rbbm/README.md#reset-values @2c6e2008f01d;
  approximation; software`).
- With ``x-gpu=off`` the engine draws in the board memory directly, and in
  system memory through the card's DMA (:ref:`sgi-ati-r300-gtt`); BAR 0 is the
  board memory, except that the pages of macro-tiled surfaces go through the
  engine one access at a time (about 20 ns a byte against about 0.3 for the
  rest). The aperture byte swap has no effect:
  ``SURFACE_CNTL`` (``0xb00``) bits 20 to 23 swap the 16- or 32-bit units of
  the two non-surface apertures, and Linux's radeonfb sets them on big-endian
  hosts (``radeon_reg.h``, ``radeon_base.c``), a *software expectation* for the
  register and its bits. The model stores the register without effect, so a
  big-endian guest's pixel stores land in guest order; whether the R300
  honours the same bits is *unknown*.
- The X1's memory size and the X1's and X2's revision and subsystem identity are
  *unknown*. The X3's option ROM is not held. ``CONFIG_MEMSIZE`` reports the
  memory the model has: on a Prism, whose slot fits 128 MiB, a real X3 reads
  ``0x1000_0000``, 256 MiB, behind its 128 MiB BAR (*inferred*).
- The X3's secondary function has the two BARs a Prism shows and nothing behind
  them. Whether the second function is a second head, a window onto the same
  memory or something else is *unknown*.
- With ``x-gpu=on`` (:ref:`sgi-ati-r300-gpu`) a guest fence arrives after its
  batch's GPU time and one wake-up of the main loop, later than on the CPU
  engine.
- With ``x-gpu=on`` a guest read or write of a surface the GPU owns waits for
  every batch already submitted and a copy of the surface, with the other
  vCPUs' device accesses queued behind it.
- With ``x-gpu=on`` collecting guest stores waits for every vCPU, so a stall of
  one vCPU stalls the machine.

.. _sgi-ati-r300-tests:

Tests
=====

``tests/qtest/ati-r300-pci-test.c`` runs the card on a plain PC (``-machine pc``)
and checks the configuration space, the BAR sizes, the register window, the
index and data ports, the interrupt line and its mask, the option ROM, a reset,
the ring in little-endian dwords and through the ring's byte swap field, the
pump running a ring longer than one pull, both consoles, the legacy VGA decode
beside a second VGA card, the second function and migration round trips. It
needs an ``x86_64-softmmu`` build with the card enabled (see
:ref:`sgi-ati-r300-properties`). It does not run a draw. The
engine's own tests (``cargo test`` in ``rust/ati-r300``) cover the command
processor, the registers Linux's ``radeon`` probe reads first, each refusal and
the draw scenes, which the GPU parity package (run by ``cargo``, not by QEMU)
runs on every adapter and compares word for word with the CPU run. They also
drive the
DDC pads with a bit-banging master written to ``i2c-algo-bit``'s protocol and
read the EDID back, and check the comparators, the index and data ports, the
10-bit palette port and the storage registers of :ref:`sgi-ati-r300-monitor`,
each with and without a monitor. They replay the kernel's ring start and
fence around three command buffers a raw-DRM program builds from Mesa's
register values (a clear, a red triangle, a Gouraud triangle on a 64 by 64
linear buffer) and check the pixels, through the viewport at ``0x1d98`` and
a vertex-buffer draw with Mesa's prefetch bit, and the command buffers Mesa
26.2.4 sent from the Prism's guest for a blended quad and a nearest-filtered
texture (:ref:`sgi-ati-r300-linux-3d`). Their point tests check the cover
rules against the reference model's vectors and replay the guest's readback
blit of a tiled 64 by 64 buffer, whose copy is the identity and flips when
``GA_POINT_T0`` and ``T1`` are exchanged (:ref:`sgi-ati-r300-points`). A bridge
whose aperture maps 16 KiB pages to scattered memory, with an invalid entry,
stands in for the TIOCA to check that the same readback blit, a texture upload,
a clear and a depth test work in surfaces in system memory
(:ref:`sgi-ati-r300-gtt`). A set of draws into each colour format and tile
layout checks the stored words, the lane mask and the blends against a small
model of voyager's format page, and that each format the model lacks is refused
by name.
``tests/qtest/ati-r300-test.c`` reaches the pad, the comparator and the two
ports through a real card on the SGI :term:`PIC`, screendumps head 0 after
the registers of a Linux 1024 by 768 mode set, and reads the R420's identity,
BARs and four-pipe register through ``product=x3`` (:ref:`sgi-ati-r300-r420`).
The R420's cargo tests start an engine as Linux's ``r420_init`` does and read
back ``0x1f``, ``0xf`` and ``0x3``, check the vertex program and fragment-code
vectors of the page, run programs of 64 to 512 ALU instructions and the
130 ALU and 40 texture node against the single instruction that adds the
same sum, reach temporaries above 31, compare discards with the thresholds, and
replay nine of the guest's command buffers with the R420's stream changes
applied for the same pixels as the R350's.

For the GPU mode, ``ati-r300/gpu-refused`` in ``tests/qtest/ati-r300-test.c``
checks that ``x-gpu=on`` is refused. ``x-test-gpu=on``, for qtests only, opens
the unfinished mode: ``ati-r300/gpu-start`` checks that it starts and
``ati-r300/gpu-kernel-refused`` that a kernel which does not build refuses it,
``ati-r300/gpu-2d-faults`` that a 2D launch stops the machine and
``ati-r300/gpu-drawn-reads`` that the guest reads what a GPU draw stored and
its own stores beside it survive;
all four skip on a host with no adapter. ``ati-r300/store-doorbell-draw-order`` and
``ati-r300/draw-adds-no-pages-to-the-next-collect`` check the collect at a
doorbell on the CPU engine with the collect gate on
(``x-test-collect-gate=on``), not with ``x-gpu=on``.

.. _sgi-ati-r300-platform:

SGI platform: the Onyx4 pipes
=============================

The sections above give the card's contract. Some of its facts rest on the IRIX
driver and the SGI firmware, the only software known to drive the card here;
each says so and carries its rating. This section holds what only the SGI
machine that fits the card adds.

The ``onyx4-g2`` topology of the Onyx4 host (:ref:`sgi-ip53`) fits it. The
cards are the graphics chips of the SGI Onyx4 UltimateVision pipes, which IRIX
drives as an ordinary PCI function behind a Bridge-family chip. The
``onyx4-g2`` topology builds the G2 graphics brick as a second :term:`PIC` and
offers one pipe at PCI device 1 of each of its two heads,
``-device ati-r300,bus=pic-g2-head-0.0,addr=1`` and ``bus=pic-g2-head-1.0``; a
pipe is fitted only when asked for (:ref:`sgi-ip53-graphics`). The model catalogue
calls this family ``voyager``, after SGI's publicly reported program name for
the Onyx4 UltimateVision graphics (`fxguide, July 2003
<https://www.fxguide.com/fxfeatured/exclusive_coverage_of_sgi_2003_new_product_line_-_part_1_-_overview/>`__;
`sgistuff <http://sgistuff.net/hardware/graphics/voyager.html>`__).

Sources for the facts below:

- Hardware inventories of Onyx4 pipes posted to public forums, for the PCI
  identities and the memory size, as *observed* values. The pipe appears as a
  Bridge-family chip with a ``PCI VGA Graphics`` function and a second
  function of vendor ``1002`` and device ``4e67``.
- The user's guide for the Onyx4 (:src:`007-4634-002`) for the brick
  structure: two pipes per brick, 256 MB per pipe on the FireGL X2.

The command stream the model accepts is the one the Onyx4 driver sends.

Firmware
--------

The IP35 PROM's palette routine, in the console operations table at
``0x131234e0`` of :src:`ip35-prom-6.210`, writes ``0xff`` to the DAC mask port
``0x3c6``, an index to ``0x3c8`` and three values, shifted right by 2, to
``0x3c9``, and treats the VGA DAC as the only palette: a *software
expectation*, which :src:`voyager 473243514a5e software/firmware/ip35-prom-graphics.md`
agrees with.

The IP35 PROM forwards every port its x86 emulator touches to the card's I/O
space at the same number and maps the VGA memory window for the ROM, a *software
expectation* from the port hooks at ``0x13000f9c`` to ``0x13000a74`` of the
inflated :src:`ip35-prom-6.210` image, which
:src:`voyager 473243514a5e software/firmware/ip35-prom-graphics.md` agrees with.

The firmware and the kernel run a card's option ROM in an x86 emulator before
the driver attaches, and the kernel fails the attach when the ROM BAR reads
zero, both a *software expectation*. So a card with no ``romfile`` is listed by
the firmware and never attaches. The ROM comes from the user's own IRIX
install.

Model limits
------------

- The brick is a PIC with a pipe at device 1 of each head. Whether a G2
  carries a PIC rather than an :term:`XBridge` and the head of each pipe are
  *inferred*, its widget 10 a *software expectation* of the IP35 PROM
  (:ref:`sgi-ip53-graphics`). The G2N, a node board with its own
  brick, is not built.

Tests
-----

``tests/qtest/ati-r300-test.c`` places the card on a :term:`PIC` test fixture
and checks its identity and I/O window through the PIC, the ring through the
bridge's byte swap (``Device`` bit 19 clear reverses each word, set passes the
bytes unchanged), the second function and the option ROM's published init and
mode 0x107 register sequence, replayed from the tables of the 6.5.22
``usr/gfx/ucode/VOYAGER/sg2.bin`` graphics image (the PROM run in the evidence used the 6.5.30 one), with the console
checked at 1280 by 1024 and every access handled, the head timing, and BAR 0
stores through a tiled surface (read back with translation off). It needs a
build with ``--enable-rust`` and the SGI GPU library.
