.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-follow-pointer:

==========================================
Follow-pointer audit of the display boards
==========================================

A viewer in follow mode sends an absolute pointer position, and the display
producer moves the guest's own pointer there with relative mouse motion until
the position the board reports (``sgi_scanout_cursor_report``) reaches it.
The guest draws the pointer; the host's is never shown (:doc:`display-shm`).
A board therefore does one of three things:

- the hardware has a cursor with position registers that the guest's software
  writes: the board reports from those registers, tells the viewer there is no
  cursor while the guest hides it (``sgi_scanout_cursor_hide``), and is
  steerable;
- the board is not a pointer target: it is not steerable, so a viewer's
  position is dropped instead of driving the pointer into a corner;
- the guest draws a software cursor and no register says where: the board
  needs a different design, which this page does not invent.

The position reported is what the guest's software wrote to place the cursor,
and the viewer steers the pointer to the target as it is. A board whose
registers hold the glyph's top-left corner (every board below but the RAD4)
lands the pointer's tip a hot spot's offset from the target. The RAD4's hold
the hot spot, so its tip lands on the target.

The table covers every device that makes a scan-out or a console head. Each
fact carries one of the :ref:`ratings <sgi-ratings>`, and a fact that rests
only on shipped software is at best a *software expectation*.

.. list-table::
   :header-rows: 1
   :widths: 14 18 34 34

   * - Board
     - Steering
     - Hardware cursor and who uses it
     - What the model reports
   * - O2 GBE
     - steerable
     - CRS_0 at ``0x70000`` with CRS_1 bit 0 enabling the cursor. The IRIX
       kernel writes x less the hot spot in bits 11:0 and y less it in bits
       27:16 (:re:`crime
       software/kernel/functions.md#dispatch-cursor-and-video-services
       @02f51048c9b3; software expectation; software`). NetBSD writes 16-bit
       values, and Linux's gbefb and OpenBSD never enable the cursor
       (*software expectation*). The silicon's field width is *unknown*: the
       specification's table says 16 bits and its text 12.
     - The glyph's top-left corner from CRS_0, read as two 12-bit two's
       complement fields (*inferred*, from IRIX and NetBSD agreeing for values
       from -2048 to 2047), while CRS_1 enables the cursor. IRIX moves the
       cursor with CRS_1 clear, so a cursor left clear for a frame is reported
       gone and one re-enabled sooner is not.
   * - IMPACT (MGRAS)
     - steerable
     - VC3 registers 2 and 3 hold the glyph's top-left plus 31 and register
       ``0x1d`` bits 0 and 1 enable it (:re:`gr4
       devices/vc3/cursor-and-did.md#cursor @707d504c5998; software
       expectation; software`). The IP30 kernel's form is *inferred* from the
       IP28 one. Linux, OpenBSD and X.Org's impact driver draw a software
       cursor (*software expectation*).
     - The engine's glyph corner, while both enable bits are set.
   * - VPro and Odyssey
     - steerable
     - Register ``0x2580`` is ``x << 16 | y`` and ``0x2581`` bit 0 enables the
       cursor (:re:`odsy
       devices/display/README.md#kernel-cursor-request @00f293040d71;
       software expectation; software`). That the register is the glyph's
       top-left, with no hot spot subtracted, is an *approximation*; the
       second channel is not modelled.
     - The register's position while ``0x2581`` bit 0 is set.
   * - Onyx2 KONA
     - head 0 steerable; heads above 0 not
     - IRIX draws the XMAP glyph cursor and writes its position relative to the
       owning channel's rectangle (:re:`kona devices/dg/README.md#cursor
       @4f777effef39; software expectation; software`). Heads above 0 are
       other video channels, which the guest does not use as a desktop.
     - Head 0: the glyph box's origin (else the DAC image's) less channel 0's
       window origin, while either shows. The engine draws the number as a
       managed-area coordinate, so this is where the glyph shows on head 0 and
       is the hardware's place only where the window starts at the origin, an
       *approximation*. The channel-select register is ignored (*approximation*).
   * - GR2 (Indigo2 Elan, Extreme)
     - steerable
     - The VC1's registers less origin terms that come from the timing file in
       use (:re:`gr2 devices/vc1-express/README.md#cursor @209a573e5b77;
       software expectation; software`). The hot spot is software's.
     - The engine's glyph corner while the cursor is shown. Under the built-in
       72 Hz timing the model's terms are 240 and 34, so it is about 10 pixels
       right and one low there (*inferred*: the mapping from a mode's totals
       to a timing file is).
   * - LG1 (Indigo Entry, Express)
     - steerable
     - The VC1 draws a 32 by 32 cursor: registers ``0x22`` and ``0x24`` hold the
       pointer plus ``0x8c`` and ``0x27`` less the hot spot, and ``SYS_CTL``
       bits 5:4 enable it (:re:`newport
       devices/vc1/cursor.md#registers-hdr @822df8cdf015; software
       expectation; software`). The IRIX X server and kernel write them;
       NetBSD and OpenBSD only clear the bits or draw a software cursor, and
       Linux has no Indigo driver (*software expectation*).
     - The glyph's top-left (the registers less their constants) while both
       enable bits are set.
   * - PsiTech RAD4 and RAD4-KM
     - steerable
     - The IBM RGB561 cursor: enable in index ``0x30`` bit 0, hot spot in
       ``0x34`` and ``0x35``, location in ``0x36`` to ``0x39``, which the chip
       acts on when ``0x39`` is written. The location is the hot spot's own
       screen coordinate (:re:`psitech
       devices/rad4/README.md#bar2-framebuffer-and-board-registers
       @9e99d20d9b04; established; spec page`). The IRIX X server writes the
       pointer's own position there with no correction (:re:`psitech
       devices/rad4/README.md#bar2-framebuffer-and-board-registers
       @9e99d20d9b04; software expectation; software`).
     - The location registers, once the last position byte is written or the
       enable or hot spot changes, while the cursor is enabled. It is the
       pointer's tip.
   * - PsiTech RAD1 (Origin 200)
     - not a scan-out
     - A Permedia 2 with hardware cursor registers (``0x4060`` to ``0x4078``
       and the indexed ``0x05`` and ``0x07`` to ``0x0c``), which the model does
       not decode. Which X server drives the board is *unknown*; none is held.
     - Nothing. It is a console display-shm does not list, so its head has no
       pixels and no steering. A pointer-following RAD1 needs a scan-out
       first.
   * - ATI R300, R350, R420 (Onyx4, Prism)
     - steerable
     - ``CUR_HORZ_VERT_POSN`` at ``0x264`` and ``0x364`` less
       ``CUR_HORZ_VERT_OFF`` at ``0x268`` and ``0x368``, enabled by
       ``CRTC_CUR_EN`` (bit 16) of ``CRTC_GEN_CNTL`` (``0x50``) and
       ``CRTC2_GEN_CNTL`` (``0x3f8``). The layout is Linux radeon's (*software
       expectation*) and the IRIX X module writes the same registers
       (:re:`voyager devices/display/bit-layouts.md#bit-layouts
       @61b710ebd660; inferred; software`).
     - Each head's image corner, position less offset, while its enable bit is
       set. The glyph is not drawn into the picture, an *approximation*.
   * - Arsenic (VisWS Cobalt)
     - steerable
     - Position at ``0x70000`` (x in bits 11:0, y in 27:16, two's complement),
       control ``0x70004`` bit 0 showing the cursor (:re:`cobalt
       devices/cobalt-graphics/display-engine.md#colour-map-gamma-cursor-video-capture
       @7b44fd7f71b2; software expectation; software`). The Windows NT 4.0
       display driver and the Windows 2000 display driver, which has the same
       cursor code, position it with the pointer less the hot spot and hide it
       by parking it with the control word 0. The Windows 2000 frame buffer
       miniport writes only the control word, and the :term:`PROM` and Linux's
       sgivwfb write the control word 0, so the cursor is never shown
       (*software expectation*).
     - The position while the show bit is set. A guest with a software cursor
       reports nothing and needs a different design.
   * - XT-DIGVID (DM2)
     - not steerable
     - A video transmit and receive board. Its scan-out shows the last output
       frame, not a desktop (:doc:`hardware/xt-digvid`, *inferred*, bounded by
       the sources searched); the Octane2's desktop is on its graphics board.
     - Nothing.
   * - Generic consoles (VGA, G364, others)
     - not an SGI scan-out
     - Relative mouse, or absolute when a USB tablet is attached.
     - Nothing; a software cursor there needs a different design.

Tests
=====

- ``display-shm-machine-test``: the GBE, IMPACT, VPro and KONA reporting a
  position while the cursor is shown and none when it is hidden.
- ``ati-r300-test``, ``psitech-rad4-test``, ``sgi-lg1-test`` and
  ``sgi-arsenic-test``: the position registers reaching a viewer, hidden until
  enabled, and none again when disabled.
- ``octane-xt-digvid-video-test``: the DM2 head not offering steering.
