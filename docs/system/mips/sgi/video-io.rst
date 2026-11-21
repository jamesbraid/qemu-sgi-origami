.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-video-io:

====================================
Video outputs as displays and files
====================================

A board's video output is its own QEMU console, and can also be recorded to
a file. Today the DMediaPro DM2 (:ref:`sgi-xt-digvid`) is the only board
with the console; its input side is not wired yet. The Octane Digital Video
option (:ref:`sgi-galileo`) takes the file sink and has no
console.

The console
===========

The DM2's output pipe adds one graphic console to the machine, named for
the board's device id (``-device sgi-xt-digvid,slot=widget-10,id=dm2``).
Its size is the active raster of the latest timing record the guest sent
(720 by 487 for 525-line video) and it shows the last frame the guest
played out, an interlaced frame as its two fields woven into one picture.
Nothing is deinterlaced or scaled. It appears wherever QEMU shows consoles:

- GTK: another tab of the window.
- VNC: ``-vnc :1,display=dm2,head=0``.
- SPICE: as another display of the machine.
- ``screendump`` over QMP: ``device=dm2``, ``head=0``.

The console is empty until a timing record arrives and a frame completes.
The picture is converted from limited-range YCbCr with the BT.601 matrix up
to 720 samples wide and BT.709 above, chroma repeated across each pair of
pixels. Window capture of a console, such as OBS does, is sampled at the
capture tool's rate and is for monitoring; the file sink is exact.

The file sink
=============

.. code-block:: shell

   -device sgi-video-file-sink,id=rec,path=out.y4m
   -device sgi-xt-digvid,slot=widget-10,id=dm2,out-sink=rec

``path`` is a Y4M file: one ``FRAME`` per frame the board played out, the
header giving the raster, the frame rate as a ratio, ``It`` for an
interlaced frame (the first stored line is the earlier field's, which
the DM2 page rates an approximation) and ``C422p10`` (10-bit samples in
16-bit little-endian words) or ``C422`` for 8-bit packings. An interlaced
frame is written woven, as the guest stored it. FFmpeg and most video tools
read the file; compression is theirs to do, as QEMU has no codec. A frame
whose raster differs from the header's is dropped and logged, since Y4M
has one raster.

The frames are written by a thread. In realtime a full queue (8 frames)
drops the frame and counts it. With ``-icount``, or ``lockstep=on`` on the
sink, the board waits for room instead, for at most 10 seconds, after which it
logs the stuck writer and drops the frame. A write error is logged once and
every later frame is dropped and counted. Lockstep without ``-icount`` waits
on the host's writer, so the run is not deterministic; ``-icount`` makes
virtual time follow the instructions run. The sink's ``frames`` (sent),
``written`` and ``dropped`` properties are readable with ``qom-get``. Its
properties are ``path`` (required), ``lockstep`` and ``repeat``. A raster the
guest's timing record sets is limited to 4096 by 2304.

A board that plays out a black frame every field makes a file that grows at
the frame rate whatever is on screen. ``repeat=index`` (the default is
``repeat=full``) writes a frame identical to the last one written only to an
index, ``path`` with ``.idx`` added, and leaves it out of the Y4M file, which
stays a standard file for any reader. The index has one text line per frame
the sink recorded, ``N NS K``: the frame's number counted from 0 as the board
sent it, the machine's virtual clock in nanoseconds when it was sent, and
``W`` if the frame is in the Y4M file or ``R`` if it equals the latest ``W``
frame before it. A gap in the numbers is a frame dropped, as above. The
Y4M file holds the ``W`` frames in order, so a reader rebuilds every frame by
repeating the latest ``W`` one, and every frame's timing from the index.
The writer thread compares each frame with the last full frame, which it
keeps; a frame of another format is dropped as before. ``written`` counts a
repeat too, and ``repeated`` counts those alone. A write error on the index is logged once
and the sink goes on writing every frame in full, unindexed; the index file
name is in the log.

The DM2 reads its frames in the packing named by ``x-packing`` (``8``,
``10``, ``10in16l`` or ``10in16r``); see
:ref:`sgi-xt-digvid-payload` for why that is a property.
