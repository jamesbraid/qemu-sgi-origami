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

A board that draws on the GPU lends its images instead of pixels to a viewer
that takes them; see the VPro's :ref:`GPU back end <sgi-odyssey-gpu>`.

Cursor and pointer steering
===========================

Every SGI pointer is a relative PS/2 mouse, so a viewer's absolute pointer
relies on pointer steering, which closes a loop on the cursor position the
guest reports. The VPro, the IMPACT and the O2's GBE report the position of
the glyph they draw into their own pixels. None reports a hot spot, so the
pointer lands the hot spot's offset in the glyph away from a target. Each
board's page says how it reads the position. The RAD4 reports the position
its cursor location registers hold, which is the hot spot itself. The
KONA draws its DAC cursor into the picture and reports the cursor's image
origin, which head 0 reports and steers by; its other heads have no cursor
and do not offer steering.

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
- the RAD4's cursor registers appearing in the steering block.
