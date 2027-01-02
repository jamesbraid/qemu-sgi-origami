.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-video-io:

====================================
Video outputs as displays and files
====================================

A board's video output is its own QEMU console, and can also be recorded to
a file. Three boards have one: the DMediaPro DM2 (:ref:`sgi-xt-digvid`) and
the HD I/O board (:ref:`sgi-xt-hdio`), whose inputs can be fed from a file
(below), and the DG5-2's GVO option board
(:ref:`sgi-kona-gvo`), whose console is its channel's head of the pipe and
whose frames reach a sink through a scan-out tap (below). The Octane Digital
Video option (:ref:`sgi-galileo`) takes the file sink and a source for
capture, and has no console. The Galileo's capture source is a test
pattern or a Y4M file. The DIVO (:ref:`sgi-divo-page`) plays out to a sink on
pipe 1 and captures from a source on pipe 0, and has no console.
The O2's own video ports take a sink and two sources, and have no console
(:ref:`sgi-video-o2`).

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
pixels. A whole frame that a DM2, DM3 or HD I/O board sends as RGB is shown as
it is. Window capture of a console, such as OBS does, is sampled at the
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
virtual time follow the instructions run. The board waits holding QEMU's
main lock, so the monitor and the rest of the machine stall for that time.
The sink's ``frames`` (sent),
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

The file source
===============

.. code-block:: shell

   -device sgi-video-file-source,id=clip,path=in.y4m,loop=on,timecode=01:00:00:00
   -device sgi-xt-digvid,slot=widget-10,id=dm2,in-source=clip

The file's raster and rate become the DM2 input signal, for the rasters the
DM2 page lists (a 486- or 487-line 525 file both count); a file is never
scaled, so a guest that asked for another standard sees the library's
mismatch. The properties are:

``path`` (required)
  a Y4M file with 4:2:2 samples (``C422`` or ``C422p10``) and plain
  ``FRAME`` markers (frame parameters are not supported), or a raw file
  with ``format=raw``, or a named pipe. A Y4M header line longer than 1023
  bytes is refused. Opening a named pipe waits for a writer, so the machine
  does not finish starting until a writer has opened it and sent the header
  line; nothing times out.
``format``, ``width``, ``height``, ``depth``, ``rate``, ``fields``
  for ``format=raw`` only: ``y4m`` (the default) or ``raw``; the raster up to
  4096 by 2304; ``depth`` 8 or 10 (default 10); ``rate`` as ``30000/1001``
  (the default); ``fields`` ``progressive`` (the default), ``tff`` or
  ``bff``. Raw frames are the same planar layout as Y4M.
``loop``
  ``on`` starts the file again at its end. Without it the signal is lost
  after the last frame, as a tape that runs out.
``timecode``
  the SMPTE timecode of the first frame, ``hh:mm:ss:ff``, or
  ``hh:mm:ss;ff`` with drop-frame numbering at 29.97 and 59.94 Hz (quote the
  ``;`` in a shell). The DM2 has no timecode path, so it is counted for
  ``timecode-now`` and not handed to the guest.
``lockstep``
  see below.

A thread reads four frames ahead. In realtime a source that falls behind
repeats its last frame and counts it (``repeated``); it never drops or
skips. With ``-icount``, or ``lockstep=on``, the board waits for the next
frame instead, for at most 10 seconds, then logs the starved source and
repeats. The board waits holding QEMU's main lock, so the monitor and the
rest of the machine stall for that time. Lockstep without ``-icount`` waits
on the host's reader, so the run is not deterministic. A corrupt or truncated frame, or a read error, is
logged and ends the file: the signal is lost and nothing retries. ``frames``
counts the frames delivered, ``queued`` the frames read ahead and
``timecode-now`` is the timecode of the last frame delivered. A restored
snapshot seeks a regular file to the frame it had reached in one step; a
named pipe cannot seek, so only a position of zero restores, and that
leaves the pipe as it is. A snapshot saved with a source cannot be restored
into a machine without one: the load fails and says so. One saved without a
source restores into a machine that has one, which stays at its first frame.

A machine reset rewinds a regular file to its first frame, as a deck would:
``frames`` and ``timecode-now`` start again, and a file that had ended plays
again. A named pipe has nothing to rewind, so a reset keeps the frames read
ahead and only clears the ended state (a pipe whose writer has closed ends
again at once). ``repeated`` is not reset.

The GVO needs no sink: with none its output is discarded. To record it,
make a sink and name it on the pipe, ``-device
sgi-video-file-sink,id=rec,path=gvo.y4m`` and ``-device
sgi-kona,...,display=dg5-2-gvo,video-sink=rec``. The pipe looks the id up
once, when the machine is ready, so a pipe the machine makes before the
``-device`` exists still finds it; a name with no device behind it is
reported once on the host's error output and the GVO's frames are not made.
Its file is 10-bit 4:2:2 at the GVO channel's own frame rate, interlaced
when the format is; the kona page rates the conversion.

The DM2 reads and writes its frames in the packing named by ``x-packing``
(``8``, ``10``, ``10in16l``, ``10in16r`` or the RGB packings ``444_8`` and
``444_10``); see
:ref:`sgi-xt-digvid-payload` for why that is a property.

The input source
================

A board that captures takes frames from a source, which is the built-in
test pattern unless the board is given a Y4M file (the Octane Digital Video
option's ``capture-y4m`` property, :ref:`sgi-galileo`). Nothing is read from
a camera or a signal.

The test pattern is eight vertical bars, equal in width, in the usual order:
white, yellow, cyan, green, magenta, red, blue, black, at full level. A
mid-grey box, one bar wide and square, sits at half the frame's height and
steps right by its own width each frame, wrapping, so every frame differs
from the one before it. Frame 0 has the box at the left edge. The pattern is
the model's own and stands for no real signal (*approximation*).

A Y4M file is read as 8-bit ``C420`` (also ``C420jpeg``, ``C420mpeg2`` and
``C420paldv``), ``C422`` or ``C444``, with plain ``FRAME`` lines; the frames
are mapped, not loaded, so a long file costs no memory, and they loop at the
end. Interlace, aspect and frame-rate tags are ignored. Each frame is converted
from limited-range YCbCr with the matrix of the output side (BT.601 up to 720
samples wide, BT.709 above) and scaled to the board's raster by nearest
pixel, with no filtering. A file that is not Y4M, is deeper than 8 bits or
holds no whole frame stops the board at realize with the reason; a later
frame whose header is not a plain ``FRAME`` is not checked then, and capturing
it fails. The conversion and scale are an *approximation*; the real board's
input converter follows the settings the guest gives it, which the model does
not read.

.. _sgi-video-o2:

The O2's ports
==============

.. code-block:: shell

   -global sgi-mace.video-in-primary=pattern
   -device sgi-video-file-sink,id=rec,path=out.y4m
   -global sgi-mace.video-sink=rec

``video-in-primary`` and ``video-in-secondary`` are ``pattern`` or a Y4M
file, and ``video-standard`` is ``ntsc`` or ``pal``. A file's YCbCr samples
reach the port unconverted. The sink takes 8-bit frames of what the output's
port E carries. :ref:`sgi-mace-video-host` has the
rest, and :ref:`sgi-mace-av` the analog video module and camera.

Scan-out timing, taps and wide pixels
=====================================

The boards that draw through the shared scanout (the VPro, the IMPACT, the
InfiniteReality, the O2's GBE, the PsiTech RAD4) run each head's retrace on QEMU's virtual
clock, from the video timing the board holds: a frame is ``frame_clocks`` of
a ``clock_hz`` clock, split into ``fields`` retraces for interlaced and
field-sequential formats, with ``lines`` lines for a line counter. Retrace
n falls at epoch + n frames / fields, computed from the epoch so that the
phase does not drift. The retrace runs with no viewer attached. The device
pulses its ``sgi-vsync`` output, a named GPIO, at each one, which is the
edge a genlock or ImageSync model will take. What the beam is doing at any
virtual time (the last retrace, its time, its field, the lines since) is a
function of the mode, so it is exact between a retrace and its timer.

Pixels are resolved only for something that reads them: a console update,
a display-shm sample, or a tap. A tap is a consumer a model adds to a head
and is handed the whole picture, cursor drawn, at each frame start or each
field. A head with none resolves no line at its retrace. A model whose
colour maps carry 10 bits can give a tap x2b10g10r10 pixels as well (the
DRM XBGR2101010 order: red in bits 9:0, green 19:10, blue 29:20), whose
top 8 bits are the 8-bit picture; consoles and display-shm viewers keep the
8-bit picture. The RAD4 gives wide pixels from its gamma tables' ten bits
(:re:`psitech devices/rad4/README.md#colour-output-chain-and-gamma
@9a7e031e9ec0; established; spec page`),
and the VPro from its colour maps' ten bits (see the VPro page for what is
known of the board's output). The KONA's GVO channel gives ten of the
gamma RAM's twelve bits. A KONA monitor channel gives 8-bit precision in a wide
word, the 8-bit picture with its top bits repeated, because its display chain
cuts to 8 bits before its DAC
(:re:`kona devices/dac/display-chain-rounding.md#2-gamma-output-to-the-dac-inputs
@bdc966718490; inferred; software`),
except its DAC cursor's colours, which keep ten
(:re:`kona devices/dac/display-chain-rounding.md#3-cursor-colours-and-gamma
@bdc966718490; software expectation; software`).
The MGRAS engine keeps the DAC gamma's ten bits
(:re:`gr4 devices/mgras/visual-buffers.md#colour-chain-depth-colour-map-gamma-and-dac-mgras--impact-octane-and-indigo2
@3c9bf418a6cd; software expectation; software`), but its shell offers no wide
pixels yet.

Under qtest a device's first head also takes ``x-test-tap`` (set true to add
a tap), and ``x-test-tap-frames`` and ``x-test-tap-hash`` (the count of
pictures and an FNV-1a 64 hash of the last one's 0x00RRGGBB words, and
``x-test-tap-hash10`` for its 10-bit words, 0 where the head gave none).

Video overlay windows
=====================

A board that mixes a video input over the graphics screen, such as the
Octane's video board with its three preview windows
(:re:`chips devices/octane-digital-video/README.md#201-the-window-request-and-where-the-registers-live
@54384fb55f09; software expectation; software`),
registers a provider
with the head (``include/hw/display/sgi/scanout-overlay.h``). The scan-out
pulls the windows from it at each retrace and before it resolves lines for a
console, a display-shm sample or a tap: for each of up to three windows a
rectangle in display pixels and lines, an enable, and the video frame inside
it (x8r8g8b8, B8G8R8, packed or planar 4:2:2) with a generation counter. An
enabled window's rectangle replaces the graphics pixels under it, with the
cursor still over it, and a changed rectangle, enable or generation repaints
the lines under the old and new rectangles. Screendumps, taps (wide ones get
the window's 8 bits widened) and display-shm viewers see the composited
picture. A head with no provider, or none of whose windows is on, takes the
unchanged path.

The composite runs on the CPU, so while any window is on the head's GPU lend
is off and a viewer gets the CPU frame, an *approximation* that costs the
lend's saving on that head only. A window shows the part of the video frame
chosen by a signed source offset and a zoom or decimation fraction N/D
(:re:`chips devices/octane-digital-video/README.md#215-the-offset-registers-origin-and-offset-controls
@54384fb55f09; software expectation; software`,
:re:`chips devices/octane-digital-video/README.md#213-zoom-and-decimation
@54384fb55f09; software expectation; software`): the
pixel at (x, y) in the rectangle shows video pixel (``src_x`` + (x - left) *
D / N, ``src_y`` + (y - top) * D / N), and anything outside the frame shows
the graphics. The provider may instead ask for the whole frame stretched to
the rectangle. Both sample the nearest video pixel, an *approximation*: the
video board's own filter is *unknown*. 4:2:2 samples are limited range,
BT.601 up to 720 pixels wide and BT.709 above, the video port's matrices, an
*approximation* that does not read the board's colour space converter.
Windows lie in order, the last over the others; the real order is *unknown*.

Under qtest the first head also takes ``x-test-overlay`` (set true to
register a provider with one window) and ``x-test-overlay-enable``,
``-left``, ``-right``, ``-top``, ``-bottom``, ``-scale`` and ``-colour``, the
red byte of its 16 by 8 test frame.
