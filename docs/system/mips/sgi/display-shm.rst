.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-heads-display-shm:

======================================
SGI graphics heads on display-shm
======================================

The SGI graphics models publish their consoles to external viewers through
``-device display-shm``, the display protocol that :doc:`/interop/display-shm`
defines. This page says what is particular to the SGI heads. The wire, the
frame and input rules and the extensions are the interop page's, and so is
the viewer's side of everything below. The machine properties ``display-shm``
and ``display-shm-socket`` (protocol version 3) are gone: a viewer speaks
version 4.

Heads
=====

The models that draw through the shared scan-out (the VPro, the IMPACT, the
InfiniteReality, the O2's GBE and the PsiTech RAD4) each create one console
for each head, in the order the board creates them, and each console is a
head of the display. A head's reference frame is the console's surface:
the scan-out resolves the lines that changed, and only while a viewer is
waiting for the head. A machine with none publishes no SGI head. The PsiTech
RAD1 does not use the shared scan-out and publishes nothing.

While an ATI R300's VGA core draws its first head
(:ref:`sgi-ati-r300-vga`), that head's reference frame is the console surface
the core drew, polled with the display refresh.

Nothing tells the R300 model that a guest stored into the frame buffer, so in
a native mode a waiting viewer has the head composed once a frame and is sent
the lines that changed. While nothing changes the model looks less often, down
to once every eighth frame, so the first change after a still picture can take
that long to arrive. A mode whose pixel clock the model cannot derive has
no retrace and is not sampled this way.

A board that draws on the GPU lends its images instead of pixels to a viewer
that takes them; see the VPro's :ref:`GPU back end <sgi-odyssey-gpu>`.

Cursor and pointer steering
===========================

Every SGI pointer is a relative PS/2 mouse, so a viewer's absolute pointer
relies on pointer steering, which closes a loop on the cursor position the
guest reports. The VPro, the IMPACT, the O2's GBE and the KONA's head 0 report
the corner of the glyph the guest draws, not its hot spot, so the pointer
lands the hot spot's offset in the glyph away from a target. The RAD4 reports
the hot spot itself, and the LG1, the ATI boards and the VisWS's Arsenic the
position their cursor registers hold. Each board's page says how it reads the
position. The KONA's other heads, the DM2 video board and any other head
without a cursor do not offer steering. :doc:`follow-pointer` audits every
board.

An SGI machine has one PS/2 keyboard and one PS/2 mouse, so keys and buttons
name no head and go to the machine's own handlers.

Tests
=====

``tests/qtest/display-shm-machine-test.c`` starts SGI machines with the
display device and plays a viewer:

- a frame against ``screendump``, and the damage a changed pixel marks;
- the VPro's, the IMPACT's and the GBE's cursor position register writes
  appearing in the head's pointer-steering block;
- retrace pacing, the retrace following the loaded mode, and a swap on an
  idle engine;
- scan-out taps, with and without a viewer;
- the RAD4's, the LG1's and the ATI boards' cursor registers appearing in the
  steering block, and the DM2's head not offering pointer steering.
