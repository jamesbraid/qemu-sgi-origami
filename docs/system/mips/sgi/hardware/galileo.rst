.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-galileo:

====================================
Galileo: Octane Digital Video option
====================================

Used in :ref:`sgi-ip30` (Octane with IMPACT graphics). The Octane Digital
Video option is a video board in the Octane's :term:`XIO` module, and
Galileo is the family name of its video chips. The model is revision 1.5,
the one ``hinv`` prints as ``GALILEO15``. Its registers sit in an option
window of the IMPACT graphics board, and its DMA and interrupts go through
a :term:`Bridge` that runs in GIO mode (:ref:`sgi-galileo-sources`). The
``octane`` and ``octane2`` machines take it with ``-device
sgi-galileo,slot=widget-10``; no catalogue entry or default fits it.

.. seealso::

   Platform pages: :ref:`sgi-ip30`.

   Related parts: :doc:`mgras` (the graphics board that carries the
   registers), :doc:`bridge` (the chip the GIO side reuses),
   :doc:`xt-digvid` (the other Octane video board).

The model is at the level where IRIX and the video layer see the option
present, enumerate it, open it, set up a video path and play frames out of
guest memory to a file sink. It has no signal source and no other register
behaviour than what is listed below. Facts are rated as described in
:ref:`sgi-ratings`. No register map is published. Everything here is read from
the behaviour of the shipped driver and video library, so it is a *software
expectation* at best, and where the software does not say, the page says so.

.. _sgi-galileo-sources:

Sources
=======

- The shipped IRIX 6.5 video driver and video library, and the Discreet
  Smoke 5.0, Flame 7.6 and Flint 8.3.4 video layers, for what they do to
  the hardware. Every *software expectation* below comes from them.
- *Indigo2 IMPACT Video Programmer's Guide*, 007-3182-003, for the names
  of the alpha blender (p. 2), crosspoint (p. 72), CC1 (pp. 25, 72), VGI1
  memory nodes (p. 25), colour-space converter (p. 103) and texture map
  interface (p. 123). That guide covers the Indigo2 part, so the Octane
  parts' use of these names is *inferred*.
- Linux's SN inventory header, ``include/asm-ia64/sn/invent.h``, which
  defines ``INV_VIDEO_MGRAS`` as "Galileo 1.5 video" (the linux-2.5.0
  snapshot in the Linux history set, line 505; the Linux/MIPS 2.4 tree has
  it at line 506).
- *OCTANE Digital Video and OCTANE Compression Installation Guide*,
  007-3466-001, for the inventory line (Table 1-3, p. 35) and the XIO
  slot layout (pp. 13-14). Public Usenet posts with the board's name and
  inventory lines are cited in the identity table. The guide has no
  register map.

.. _sgi-galileo-identity:

Identity
========

.. list-table::
   :header-rows: 1

   * - Fact
     - Value
     - Rating
   * - Board name line
     - ``GALILEO15 Board: part 030-0931-003 rev C``, as ``hinv`` printed it
       in Usenet posts ``a43mev$8cn@netaxs.com`` (comp.sys.sgi.hardware,
       2002) and ``aud1v6$slq$1@news.lucky.net`` (comp.sys.sgi.admin, 2002)
     - *observed*
   * - Inventory line
     - ``Digital Video: unit 1, revision 4.2, TMI: revision 2, CSC:
       revision 1``, as ``hinv`` printed it in the post
       ``aud1v6$slq$1@news.lucky.net`` and in 007-3466-001 Table 1-3; the
       driver builds it from the revisions below
     - *observed*
   * - Board revision byte
     - ``0x24``
     - *inferred*
   * - TMI revision
     - ``2``
     - *inferred*
   * - CSC revision register
     - ``0`` (the driver adds one)
     - *inferred*
   * - Product ID
     - ``0x11``
     - *software expectation*
   * - Graphics board
     - one IMPACT (MGRAS) board must be present
     - *software expectation*

.. _sgi-galileo-gio:

GIO-mode Bridge
===============

The driver's two attach paths split one widget part number by the Bridge's
mode: the part ``0xc002`` from manufacturer 54 with status bit 5 clear
belongs to the video driver, and the same part with the bit set is a PCI
Bridge (*software expectation*). The model runs its own :term:`Bridge`
core with the strap clear (*approximation*: the chip's other GIO-mode
differences are *unknown*). The driver reads the product ID of four GIO
slots at word offset 4 of each slot window, at window offsets ``0x200000``,
``0x600000``, ``0x700000`` and ``0x800000`` (*software expectation*).

.. list-table::
   :header-rows: 1

   * - Window offset
     - Read, 32 bits
     - Rating
   * - ``0x200004``
     - low 7 bits ``0x11``: the board's product ID
     - *software expectation*
   * - ``0x600004``, ``0x700004``, ``0x800004``
     - ``0``: no board
     - *software expectation*
   * - ``0x200000``, 8 bytes
     - the same register as a 64-bit read: bits 6:0 must be ``0x11``, and
       bits 15:8 are the VGI1 revision, which the model returns as 0
       (*software expectation* for the test and the revision's place,
       *approximation* for the value)
     - *software expectation*
   * - ``0x200020``, 8 bytes
     - the chip ID, read and not checked; the model returns 0
     - *software expectation*
   * - 8-byte write at ``0x200010``
     - accepted and dropped; the driver stores a mode word ``0x101``
     - *software expectation*
   * - 8-byte accesses at ``0x201000`` and ``0x202000``, plus the offsets
       in :ref:`sgi-galileo-vgi1`
     - the two DMA channels' registers
     - *software expectation*
   * - anything else in ``0x200000`` to ``0xbfffff``
     - ``0``; the access is logged as unimplemented
     - *unknown*

Without the identification register the driver clears its VGI1 state and
warns "No VGI1 present"; several later driver paths (the media stream
counter and time stamp read, triggers and the forced reset) then
dereference that state, so the model answers it (*software expectation*).

The model wires GIO interrupt line *n* to Bridge interrupt pin *n*
(*approximation*; how the chip routes GIO lines is *unknown*). The driver
allocates lines 4 (DMA), 6 (CC1) and 7; the model raises 4 and 6.

.. _sgi-galileo-option-window:

Option window
=============

The registers are bytes in the graphics board's window, at the graphics
base plus the offsets below (*software expectation*; what the window is
on the hardware is *unknown*).

.. list-table::
   :header-rows: 1

   * - Offset
     - What
     - Rating
   * - ``0x61000``
     - the probe stores ``0x4210`` (32 bits); the graphics board's existing
       configuration storage takes it
     - *software expectation*
   * - ``0x70008``
     - byte, reads ``0x11`` when the option is fitted
     - *software expectation*
   * - ``0x72800``
     - blender block (alpha blender)
     - *software expectation*
   * - ``0x73000``
     - CC1 block (CC1, crosspoint and input/output control)
     - *software expectation*
   * - ``0x73400``
     - control block (the board's own, with the TMI pair)
     - *software expectation*
   * - ``0x73800``
     - CSC block (colour-space converter)
     - *software expectation*

In a block, direct register *n* (0 to 7) is the byte at ``block + n * 0x80
+ 8``. An indirect register is reached through two adjacent direct
registers, the index and then the data: direct 1 and 2 for CC1, direct 0
and 1 for the control block and CSC, and control direct 6 and 7 for the
TMI. The blender takes a 16-bit address, the low byte in direct 3 and the
high byte in direct 4, and then data at direct 1 for the file of
registers 0 to 38 or at direct 2 for the second file of registers 0 to 3
(*software expectation*). The indirect ranges are CC1 0 to 80, CSC 0 to 5, blender
0 to 38, control 0 to 39 and 240 to 255, and TMI 0 to 149 (*software
expectation*, from the driver's range checks). Other offsets in a block,
other widths, and indirect numbers outside the ranges are logged and read
as zero, and writes to them are dropped (*approximation*).

The model stores a written byte and reads it back, for every register of
the five blocks, except as follows (*software expectation* for why, and
*approximation* for the model's values):

- Control indirect 37 bit 7, the I2C busy flag, reads 0. The driver polls it
  after every I2C byte.
- Control indirect 17 bits 0, 4 and 6 read 0. The driver's timer polls them
  for a pending field event; the model raises no such event, so they never
  read set (*approximation*).
- Control direct 2 reads ``0x24``, the board revision, and takes no write
  (*inferred*). The driver's reset writes 1 to control direct 3 first, which
  the model stores.
- TMI indirect 147 reads 2 and CSC direct 3 reads 0, and neither takes a
  write (*inferred*).
- TMI indirect 129, the TMI status register, has bit 1 set on every second
  read, which is what the driver's texture-transfer start waits for (it
  waits for the bit to read 1 and then 0, and gives up after a bounded
  number of reads otherwise). Only a texture transfer reads it; the model
  starts no transfer (*software expectation* for the wait,
  *approximation* for the pulse).

.. _sgi-galileo-interrupts:

Field interrupts
================

Window enable and frame writes wait for CC1 field interrupts. The driver
sleeps for the number of fields named by CC1 indirect 38 bits 7 and 5 if
either is set, and the attach sequence leaves the register at ``0xa2``
(*software expectation*). Without the interrupt the guest's video path setup
blocks. While either bit is set the model pulses GIO line 6 once per field,
every 16683333 ns of virtual time, the NTSC field period (*approximation*; the
real period follows the timing the guest selects and is *unknown*). The fields
sit on a fixed grid of virtual time: enabling joins the grid at its next
field, and a callback that runs late does not delay the field after it,
because video timing runs whether or not its interrupt is enabled
(*inferred*). The DMA verticals below sit on the same grid; one held back for
the guest waits for the next grid field, so the field counter advances once
per vertical and never by two. The pulse is an edge, so one before the Bridge
pin is enabled is lost; whether the line is an edge or a held level is
*unknown*, and the edge is an *approximation*. Clearing both bits, or a reset,
stops it. The interrupt reaches the processor only because the Bridge keeps
its interrupt destination across the link reset the guest sends while it
attaches (:doc:`bridge`).

.. _sgi-galileo-vgi1:

VGI1 DMA channels
=================

Each of the two channels has an 0x1000-byte block in the GIO window, at
window offset 0x1000 for channel 1 and 0x2000 for channel 2. All registers
are 8 bytes wide (*software expectation*).

.. list-table::
   :header-rows: 1

   * - Offset
     - Register
     - What the model does
   * - ``0x000``, ``0x010``
     - setup, interrupt enable
     - stored. A channel runs while setup bits 3:2 are not both clear and
       interrupt enable bit 0 is set (*approximation*: the setup layout is
       *unknown*; the driver writes ``0x9fff0020148c`` and
       ``0x9fff0080184c`` for channel 1, bit 13 more for channel 2, and
       bits 3:2 clear on a stop)
   * - ``0x020``, ``0x030``, ``0x040``
     - horizontal and vertical parameters, line stride
     - stored. The driver writes ``0x05a00110``,
       ``0x00f3001100f30011`` and ``0xb40``; the model reads the line count
       as the sum of the two 16-bit counts at bits 63:48 and 31:16, 243
       twice for NTSC (*inferred*), and the stride as bytes per line
       (*inferred*: four per pixel, 720 pixels; the lines in memory are
       three bytes per pixel, see below)
   * - ``0x100``
     - debug
     - stored (*unknown*)
   * - ``0x200``
     - trigger
     - stored. Writing 2 drops the channel's queued and running request
       (*approximation*: the driver writes 2 then 0 to abort a pending
       trigger; the only trigger event modelled is status bit 4 at a start
       while the register holds 1, see below)
   * - ``0x210``, ``0x220``
     - start offset in the first page, page list address
     - a write of the list address, which the driver makes after the offset,
       queues a request. Bits 39:0 are the GIO address of the page list
       (*software expectation*); the driver also sets bit 48 on a buffer's
       first list, which the model uses to send one frame per buffer (below)
   * - ``0x300``
     - status
     - bits are set by the model and cleared by writing them back
       (*software expectation* for the handler's read and write-back;
       write-one-to-clear is *inferred*)

The status the guest reads has, besides the events in bits 15:0, a line
counter in bits 26:16, the field parity in bit 32 and a free-running 15-bit
field counter in bits 47:33 (*software expectation*: the driver takes the
difference of the counter between two events as the fields elapsed and
treats a step of 2 or more as a missed field, and uses the parity for the
field order). The model advances the counter by 1 per field and toggles the
parity with it; the pair is read as it was at the last event. The line
counter reads the first vparam count at an end of DMA and 0 otherwise
(*approximation*: *unknown* what the real line counter holds). Writing a
status back clears only the events. The counter fields are not events.

The driver checks the order of the events in each channel (*software
expectation*): per request, a vertical with bit 5 (status ``0x21``; the model
adds bit 1 as the descriptor boundary, ``0x23``, and bit 4 when the trigger
register holds 1, ``0x33``, *approximation*), then an end of DMA (``0x08``) as
its own interrupt before the next vertical. A plain vertical (``0x01``)
between the two is accepted once; the model sends none, and Smoke 5.0 runs
without it (*software expectation*: whether the driver needs one in other
modes is *unknown*). An end of DMA that arrives with a vertical (``0x09``), a
second vertical while one is in flight, or an end of DMA with no start before
it makes the driver abort and set the channel up again. The model keeps them
apart: the end of DMA is raised half a field after the start vertical, once
the guest has cleared the vertical, and the next vertical is held back until
the end of DMA has been cleared, so a slow guest stretches a field
(*approximation*). Bit 8 rides on the end of DMA when the transfer cannot be
read (*approximation*: the error bits' meaning is *unknown*). The end of DMA
waits for the vertical to be cleared even when the guest has masked its enable
bit, so ``0x09`` is never read. Bit 2 and the other bits are never set. GIO
line 4 is held high while any channel has a status bit that its interrupt
enable allows, and falls when the guest has cleared them (*approximation*: the
line's type is *unknown*; the Bridge sends an interrupt on each rising edge).

A request starts on the first field after it is queued, ends half a field into
it and the next queued request starts on the next field (*approximation*: the
real timing follows the signal; a triggered start waits for no event). A
channel with no request queued sees a plain vertical (``0x01``) in each field
instead (*approximation*). The one-field length is a *software expectation*
for capture mode 0, which Smoke 5.0's Input Clip uses: the driver queues each
frame buffer as two requests, a page list for each of its two fields written
to the page list register one after the other, the first with bit 48 set, and
completes the buffer on the second end of DMA, so the video library's
transfer-complete event comes every two requests. The expected count of ends is
1, doubled for mode 0 (:src:`ip30-kernel-6.5.13f-video 0xa800000020125ca8`,
:src:`ip30-kernel-6.5.13f-video 0xa80000002012a710`), and the buffer keeps a
second page list only when a flag in the request is set (the test at
:src:`ip30-kernel-6.5.13f-video 0xa800000020125ce4`, the store at
:src:`ip30-kernel-6.5.13f-video 0xa800000020125cf0`). The alternating page list
writes are in the model's register trace of the guest (a *software expectation*
of the guest, from a model run). The IMPACT Video Programmer's Guide,
007-3182-003, Table 4-1, gives that event once per video unit, a field or a
frame by capture type; the frame period comes from the driver's count and
Smoke's runs. The same length for playback and for capture mode 4 is *inferred*
(mode 4 is counted twice like mode 0; no playback path was read). The doubling
tests the mode and not the flag, so a buffer with one list in mode 0 or 4 still
expects two ends; what the driver programs for one list is not shown. Each
request still moves a whole frame into its page list (*approximation*: what a
one-field request carries is *unknown*; both lists of a buffer are 86
entries). A capture advances the source by one frame per pair: a request whose
list write has bit 48 does not advance it, the next does (*approximation*), so
the clip runs at the frame rate; two lists of one buffer hold the same frame.
The transfer reads the page list: 8-byte entries, the low 32 bits of each a
GIO address shifted right by 14, so a page is 16 KiB (*inferred*: the driver
sets the 16 KiB page size in the system mode, and the pages read back as the
clip's frame). Smoke 5.0 queued lists of 86 entries for a 1,399,680-byte frame
at stride 2880 (*software expectation*); the model reads only the entries the
three-byte pixels need, 65 for a 720 by 486 frame that starts near the top of
a page. Bits 63:32 are zero except in the last entry, which the driver gives
``0xf`` there (*unknown*, ignored). The list may hold up to 2048 entries; a
longer link to a further page is not followed. The pages are read through the
Bridge's GIO translation, so the direct map and the translation entries the
guest set apply. The Bridge's byte swapping for the slot is not applied
(*approximation*: the swap setting the driver chooses is *unknown*).

The model plays every request out unless the channel is set up to capture
(:ref:`sgi-galileo-video-in`). A stride under four bytes, less than a pixel,
fails the request in either direction (*approximation*). A frame is the lines
of all the vparam counts at the stride. A pixel is three bytes, B G R, with
the lines back to back, so a frame fills three quarters of the stride's worth
of pages. Smoke 5.0's buffers decoded that way, read from guest memory on the
model, give the clip's own picture (*inferred*). The model converts
it to studio-range BT.601 4:2:2 (*approximation*: other formats are not read;
the colour space follows the board's colour space converter, whose settings
the model does not read). The frame is 30000/1001 per second, bottom field
first, at 8 bits (*approximation*: NTSC only). With the ``out-sink`` link it
goes to a video sink (:ref:`sgi-video-io`); without one it is read and
dropped.

Playback queues a buffer's two lists the way capture does, the first with bit
48 set (*software expectation*; on the model, Smoke 5.0 Output Clip's lists
alternate with and without the bit). A request whose list has the bit sends no
frame and the next one sends it, so the sink gets one frame per buffer, at the
frame rate; a list without the bit is a whole buffer (*approximation*). Two
things the sink's picture depends on are *unknown*: whether each list carries
the whole frame or one field's lines (the model reads a whole frame from
each), and which field the parity bit names and which field a frame starts on
(the bottom-field-first tag above is a choice, not a finding).

Smoke 5.0 runs on the model, not on hardware: with a ``Vtr`` line for live
video, Output Clip (SHIFT+F9) and Process reach "Press pen to start". After
the click the driver queues requests back to back, with about 3 percent of
them followed by an abort and a set-up again (the driver's error recovery).
When the guest keeps up the sink gets the clip's 20 pictures one each at the
frame period, the first held for about a second, then black (seen in one
run). That does not happen reliably: at the default
field period the emulated guest often stops queuing requests during preroll,
the sink gets black frames or the last buffer, and Output Clip ends silently
with the timecode at preroll; with ``field-period-ns=33366666`` the clip ran
to its end once and stalled in other runs, on a heavily loaded host. The
stalls are the emulated processor not taking interrupts for 20 to 340 ms,
measured on the model: the host compacting memory inside a page fault on
QEMU's translation buffer, and the graphics model rasterising a pixel write
while it holds the big QEMU lock. A late field reads to the driver as a missed
field. The default stays one vertical per field: the driver steps its media
clock by the field counter, which advances by one per pulse, so a longer
period is a workaround, not hardware. The 6.5.13f video driver stores
16,683,350 ns as a channel's field period, at offset ``0x178`` of the channel
block (:src:`ip30-kernel-6.5.13f-video 0xa800000020129b6c`,
:src:`ip30-kernel-6.5.13f-video 0xa800000020129b70`, stored at
:src:`ip30-kernel-6.5.13f-video 0xa800000020129b78`), and 20,000,000 ns on the
other side of a byte test (:src:`ip30-kernel-6.5.13f-video 0xa8000000201299e0`,
:src:`ip30-kernel-6.5.13f-video 0xa8000000201299e8`,
:src:`ip30-kernel-6.5.13f-video 0xa8000000201299f8`) (*software expectation*
for the values; that they are the NTSC and PAL field periods is *inferred*).
The model uses 16683333 ns, exactly 1001/30000/2 (*approximation*, as above);
the 17 ns difference does not reach the field counter.

Smoke also logs ``vlSetControl failed (CSC)`` on the model. The guest's request
trace of Output Clip (a ``par`` of the video daemon and Smoke on the model; no
image address, and the video daemon was not read) shows the colour space
converter's input packing set to 32 getting an error reply, packing control 7
of node 1 set to 32 getting one too, and the converter's output packing set to
5 succeeding, with every ioctl in the window returning success (*software
expectation* of the guest, from a model run). Why the daemon refuses 32, and
whether it would on hardware, is *unknown*. On the model every driver call
around it returns success. The guest's graphics trace on the model (a model
run, with no image address) shows writes to graphics
``0x81018`` = ``0xc``, ``0x81010`` = ``0x11`` and ``0x81000`` = a descriptor,
then reads of bit 12 of ``0x20000`` (*software expectation* of the guest, from
a model run). Whether these writes load the converter's tables is *unknown*,
because the converter's register traces and these writes are not correlated,
and so is whether bit 12 is a busy flag. The model completes the sequence at
once, with the bit reading clear, and does not deliver table bytes, so the
converter keeps its power-on table and the model does not apply it to the
frame (*approximation*).

.. _sgi-galileo-video-in:

Video in
========

A channel set up for capture moves video to memory. Everything above holds
for it: the registers, the page list, the event order and the field counter,
the grid of verticals, the end of DMA as its own interrupt. A capture
request differs in what the end of DMA does and in two bits.

The software expectations below were read from three shipped images of one
guest, an Octane with IRIX 6.5.13f and its video overlays: the kernel with the
video driver linked in (:src:`ip30-kernel-6.5.13f-video`), the video library
(:src:`libvl-6.5.13-ip30`) and the Smoke 5.0 application
(:src:`smoke-5.0-ip30`). The video daemon, other IRIX releases and other Smoke
releases were not read. The register values below are what the guest wrote in
the model's register trace of Smoke 5.0 on that guest: a model run, not a
capture of hardware.

- Input Clip sets up channel 1 and then channel 2 with the same values as
  Output Clip apart from the setup word: stride ``0xb40``, interrupt enable
  ``0x2f1b``, horizontal ``0x05a00110`` and vertical ``0x00f3001100f30011``.
  Channel 2's setup word has bit 13 more than channel 1's in both directions,
  and in capture the driver reads channel 2's status at each interrupt but
  queues nothing on it (what bit 13 means is *unknown*). Which setup bit is the
  direction is not known; the model's choice is below.
- The kernel's channel setup keeps one of two interrupt-enable images, chosen
  by bit 0 of the setup flags (:src:`ip30-kernel-6.5.13f-video
  0xa800000020129908`): a set bit stores ``0x2f0b``
  (:src:`ip30-kernel-6.5.13f-video 0xa800000020129960`) and a clear bit
  ``0x211`` (:src:`ip30-kernel-6.5.13f-video 0xa800000020129b14`), and ``0x10``
  is ORed in afterwards (:src:`ip30-kernel-6.5.13f-video 0xa800000020129aa8`).
  Smoke's ``0x2f1b`` is ``0x2f0b`` with ``0x10`` ORed in. Which setup flag is
  the direction is not known, so which image a capture takes is not either. The
  ``0x211`` image has no end-of-DMA bit (bit 3).
- The driver completes a buffer only when its count of ends of DMA (status bit
  3) reaches the count the buffer expects (:src:`ip30-kernel-6.5.13f-video
  0xa80000002013282c`: count at offset ``0x28``, expected count at offset
  ``0x70``, compared at :src:`ip30-kernel-6.5.13f-video 0xa800000020132854`). A
  capture request that never ends therefore never completes a buffer. The
  expected count starts at 1 (:src:`ip30-kernel-6.5.13f-video
  0xa800000020125ca8`) and is doubled for capture modes 0 and 4
  (:src:`ip30-kernel-6.5.13f-video 0xa80000002012a710`, reached from the mode
  tests at :src:`ip30-kernel-6.5.13f-video 0xa80000002012a4d0` and
  :src:`ip30-kernel-6.5.13f-video 0xa80000002012a4d8`).
- Smoke's capture loop handles transfer complete events in an event switch that
  checks the type against 13 table entries (:src:`smoke-5.0-ip30 0x10f2ed34`),
  loads the entry from the table at :src:`smoke-5.0-ip30 0x11859008`
  (:src:`smoke-5.0-ip30 0x10f2ed48`) and jumps to it (:src:`smoke-5.0-ip30
  0x10f2ed4c`). Types 8 and 11 share one handler (:src:`smoke-5.0-ip30
  0x10f2ee08`), which adds 1.0 to a value kept on the stack
  (:src:`smoke-5.0-ip30 0x10f2ee20`); that this is a frame count is *inferred*.
  The video library's event name table gives type 11 as ``VLTransferComplete``
  (:src:`libvl-6.5.13-ip30 0x0bff4f3c`) and type 8 as ``VLStreamStopped``
  (:src:`libvl-6.5.13-ip30 0x0bff4f30`).

What the model does:

- Capture is a channel whose setup register has bit 10 set (*inferred*).
  On the model, Smoke 5.0 on an Octane runs Output Clip's
  playback with ``0x9fff0080184c`` (channel 2 ``...384c``) and Input Clip
  with Live video, the capture, runs with ``0x9fff0020148c`` (channel 2
  ``...348c``), queuing requests from the moment the Input Clip screen opens.
  The two words differ in bits 6, 7, 10, 11, 21 and 23 and agree in the rest;
  bit 0 is clear in both. Which of the differing bits is the direction is not
  known; the model takes bit 10 (playback has bit 11), the one nearest the
  format code bits, and a word that has it clear is playback. The Input Clip
  monitor drawing the pattern shows only that the model's direction follows a
  bit that is set on capture and clear on playback, which bit 7 would also do,
  so the trace does not choose bit 10 over bit 7. A trace that sets one without
  the other, or a capture of a second format, would settle it. Bits 3:2 still
  start the channel, and interrupt enable bit 0 is still required.
- Timing, events and counters are as for playback, on the same grid. At the
  end of DMA the model fetches the next frame from the source
  (:ref:`sgi-video-io`) and writes it through the page list and the Bridge's
  GIO translation into guest memory, three bytes a pixel, B G R, lines back to
  back, at the stride's four-byte pixel count (*inferred*: the playback
  packing assumed for capture, with a pixel-pattern test; on the model Smoke's
  Input Clip monitor draws the bars and the moving box correctly from these
  bytes). An unreachable list or page sets status bit 9 on the end of DMA
  (*approximation*: the meaning of the error bits is *unknown*).
- The source is a built-in test pattern, or a Y4M file named by the
  ``capture-y4m`` property. The frame count advances by one per captured
  frame, is part of the saved state, and a reset clears it.
- Setup bits other than 3:2, 10 and 13 that are set on a capture setup are
  logged as unimplemented. Whether the model's status bit 3 interrupts depends
  on the guest's enable bits. Smoke 5.0 writes ``0x2f1b``, which has it; a
  guest that takes the ``0x211`` branch gets no end-of-DMA interrupt
  (*unknown* for the model).
- The live input preview is separate from the capture; see
  :ref:`sgi-galileo-preview`.

.. _sgi-galileo-preview:

Live preview
============

The video board mixes the input over the graphics output in three windows,
A, B and C, with no graphics-side writes (*software expectation*, from the
shipped IRIX 6.5 Octane video driver and video library). The model decodes the
window registers and hands them to the graphics board's scan-out as overlay
windows (:ref:`sgi-video-io`), which composites them over the picture; a
console, a screendump and a viewer all show them. The registers are the
blender block's (``AB`` below, registers 0 to 38) and the CC1 block's
(``CC``). Window *w* (A 0, B 1, C 2) uses AB registers ``16 * w + n`` and CC
registers ``8 + 8 * w + n``.

.. list-table::
   :header-rows: 1

   * - Register
     - What
     - Rating
   * - CC 0, 1
     - left and right edge, in units of five pixels
     - *software expectation*
   * - CC 2
     - bits 1:0 top and bits 3:2 bottom, each bits 9:8 of the line
     - *software expectation*
   * - CC 3, 4
     - top and bottom line, low byte
     - *software expectation*
   * - AB 4
     - bits 2:0 the left edge's remainder, bits 5:3 the right edge's
     - *software expectation*
   * - AB 5
     - bit 0 window on, bit 1 deinterlace, bit 2 offset enable, bits 5:3
       zoom
     - *software expectation*
   * - AB 6
     - bit 0 freeze
     - *software expectation*
   * - AB 7
     - decimation, bits 2:0 (windows A and B)
     - *inferred*
   * - AB 0, 1 and 2, 3
     - signed x and y offsets, low byte first
     - *software expectation* for the registers, *unknown* for the encoding
   * - CC 5, 6
     - vertical start: bit 8, then the low byte; stored, no effect
     - *software expectation* for the registers, *unknown* for the meaning
   * - CC1 2 (B), 4 (C)
     - bit 7 set after a write that had it clear latches B or C
     - *inferred*

What the model does, with each rating:

- An edge is five times its coarse register plus the remainder, in pixels
  and lines of the graphics screen, from the top left (*inferred* for the
  units and the origin). The right and bottom edges name the last pixel and
  line, so the window holds them (*inferred*: the driver clamps the edges to
  0 to 1279 and 0 to 1023). A window with its right edge before its left, or
  its bottom before its top, shows nothing. The rectangle alone selects the
  pixels; there is no keyer, and the window is not keyed against the graphics
  colour (*software expectation*).
- AB 5 bit 0 set shows the video. The video layer's own flag to show the
  graphics is the inverse of it, so a window with the flag clear is on
  (*software expectation*). Every window is off after a reset, which is
  an *approximation*: the first-setup values are known to be zero for the
  flag, deinterlace, freeze and zoom, and the board's power-on value is not.
- Window A follows its registers. B and C take theirs at a field boundary:
  after a write that sets CC1 2 bit 7 (B) or CC1 4 bit 7 (C) from clear, the
  window changes at the next field of the grid
  of :ref:`sgi-galileo-interrupts`, so the driver's two-step write, ``0x19`` then
  ``0x99`` for B and ``0x08`` then ``0x88`` for C, takes effect one field later
  (*inferred*; which register latches which window is *inferred* from the
  order in which the driver writes them, and what the other bits of those
  registers do is *unknown*).
- The zoom field *z* of AB 5 is a zoom of *z* + 1 for 1 to 6, so 2x to 7x, and
  the decimation field *d* of AB 7 is a decimation of 1/(*d* + 1), 1/2 to 1/8.
  The video layer refuses both at once. If both are set the model logs it
  and uses the zoom. A zero in both is 1:1. The mapping to *N*\ -1 and *D*\ -1
  is *inferred*. The model passes the fraction to the scan-out as the
  overlay's ``scale_num`` and ``scale_den`` with its crop mode (the screen
  rectangle's pixel at ``x - left`` shows source pixel ``x - left`` times
  *D* over *N*), which is an *approximation*: it is a nearest-pixel scale and
  the board's filtering is *unknown*. A zoom field of 7 is logged as
  unimplemented and shows 1:1. The decimation register of window C is *unknown*
  (the driver's entry for it repeats B's, and a register 39 is out of the
  blender's range), so C has no decimation.
- The offsets crop the source: the source pixel at the window's top left is
  ``(x offset, y offset)``, the offsets counting only while AB 5 bit 2 is
  set (*approximation*). The x offset is taken as ten bits and the y offset
  as nine, two's complement across the two bytes; the driver clamps them to
  -512 and -256, and the encoding of the sign and which of the two bytes of
  window A's y offset is the high one are *unknown*. Source pixels beyond the
  frame show the graphics.
- The vertical start is stored and moves nothing (*approximation*). It is in
  video lines, and the driver computes it to centre a zoomed window
  (*inferred*), but it is not the source line of the window's top: on the
  model the driver sets a 720 by 490 window at 1:1 with starts of
  130, 202, 97 and 175 for the same size at different places, and taking it
  as a source line cut the picture from the top by that many lines, where the
  window shows the whole frame.
- Freeze, AB 6 bit 0, keeps the frame that was current when the bit was set.
  Clearing it resumes the live frame (*approximation*: the board's
  behaviour is the bit's name, nothing more).
- The live frame is the source's (:ref:`sgi-galileo-video-in`: the test
  pattern or the Y4M file), 720 by 486. Frame *n* is the one that is current
  after *n* frame periods, two field periods each, of virtual time, so a Y4M
  file plays at the NTSC rate and loops. The preview needs no capture to run
  and does not read what a capture wrote. The frame size and the rate are an
  *approximation*. The deinterlace bit is stored and has no effect
  (*unknown*).
- Bits of AB 5, 6 and 7 the table does not name are logged as unimplemented
  and stored.

.. _sgi-galileo-model:

Model
=====

``-device sgi-galileo,slot=widget-10,id=galileo`` fits the board in an
Octane option port, beside an ``sgi-mgras`` board; the board is not fitted
by default. Three archived ``hinv -mv`` listings place the board in
widget 11 and its graphics board in widget 12 (:re:`chips
devices/octane-digital-video/README.md#1-identity
@a0754035dc21; observed; measurement`). The examples and tests here use
widget 10, an *approximation*; the installation guide puts option boards in
XIO slots B, C and D and does not name a widget number (pp. 13-14). It
carries a Bridge with the board's name line. Its registers need a graphics
board: the ``graphics`` link names one, and without it the model takes the
machine's only ``sgi-mgras``, which must already exist, so a second MGRAS or
a video board listed first needs the link. Without the option, the graphics
board's probe byte reads ``0xff`` (*software expectation*). With it, bit 7
of the graphics board's ``0x071708`` byte reads clear (*inferred*, see
:doc:`mgras`); Smoke's board search needs that. The ``field-period-ns``
property sets the field period, and ``out-sink`` names a video sink for
the frames of :ref:`sgi-galileo-vgi1`, and ``capture-y4m`` a Y4M file for
:ref:`sgi-galileo-video-in` (the test pattern without it). The guest needs
the 2 x 50 MiB of low memory the driver reserves when the machine has more
than 1.5 GiB (*software expectation*); the model does nothing about it.

.. _sgi-galileo-limits:

Model limits
============

Each of these is unimplemented, and an access that reaches one is logged
as such where it can be told apart:

- Any trigger event besides status bit 4 at a start, a list
  longer than one page, the second channel's use (the driver sets it up and
  never queues on it) and the Smoke restart loop described above.
- The keyer, colour lookup tables and the EDH parts behind I2C. Their
  registers are plain storage (*approximation*).
- A video signal source besides the test pattern and a Y4M file, the
  console, genlock and the second video DMA chip.
- Preview windows beyond :ref:`sgi-galileo-preview`: the board's filtering,
  window C's decimation, interlaced fields and the effect of the deinterlace
  bit.
- The compression board.
- Channel registers other than the ten above, and accesses that are not 8
  bytes.
- CC1 indirect 38 bit 1 is stored and has no effect; only bits 7 and 5 start
  the field interrupt.
- On hardware the TMI and blender 16-bit writes go through the graphics
  board's FIFO; the model takes them as option window byte writes
  (*approximation*).
- The private ioctl set beyond what the start-up writes; the register
  values written there come from the guest's own parameters.
- Field and request timing follows the host. The field and DMA timers run on
  the virtual clock, which follows host time without ``-icount``. A callback
  that runs late re-arms on the next field boundary and does not catch up, so
  the boundaries it passed are never delivered (``sgi_galileo_field_late``
  counts them). The DMA tick also starts no request while the guest has left
  an end-of-DMA or a DONE status unread (``sgi_galileo_tick_skipped``), so a
  slow guest loses whole fields. On hardware the video timing does not depend
  on how busy the host is (*inferred*, from the board being driven by the
  video signal); on the model this is an *approximation*. Guest runs of Smoke
  5.0 capturing by timecode on a 48-CPU host at load 52 to 185 skipped 3 to 31 %
  of DMA ticks (the trace events ``sgi_galileo_field``,
  ``sgi_galileo_request_start``, ``sgi_galileo_tick_skipped`` and
  ``sgi_galileo_done_taken``) and took 26 to 58 DONE reads a second against
  a field rate of 59.94. Whether this costs Smoke timecode samples is not
  established.

.. _sgi-galileo-tests:

Tests
=====

``tests/qtest/galileo-test.c`` runs on the ``octane`` and ``octane2`` machines
and checks the probe and its absent value, the three revisions, the indirect
pairs of every block with their ranges (blender's 16-bit address included),
the VGI1 identification, the two read overrides, the TMI status pulse, the
Bridge identity and slot probes, the field interrupt's cadence, a pulse lost
before the pin is enabled, its stop conditions, a Bridge left in PCI mode, and
reset. It also runs a request through the channel (the event order, the field
counter and parity, the frame in a file sink, an armed trigger), GIO line 4
with its edge, the write-back that clears it and the enable that masks it, an
unreachable page list and the trigger abort. It also checks a held vertical
waiting for the next grid field, the end of DMA never riding a vertical when
the guest masks its enable bit, and a migration between the start vertical
and its end, after which the counter and both timers resume.

``capture-transfer``, ``capture-frames``, ``capture-pair``, ``capture-stop``,
``capture-abort``, ``capture-error``, ``capture-stride-small``,
``capture-y4m``, ``capture-reset`` and ``capture-migrate`` cover the capture
direction: the event order and counters, the bytes in guest memory against the
pattern (across a page boundary, with the bytes around the frame untouched),
the box stepping between frames and once per marked pair, stop, the trigger
abort, bit 9 on an unreachable list or a stride under a pixel, a Y4M file in
colour looping, a reset that restarts the frame count, and a migration before
the end of DMA after which the frame count carries on. ``dma-frame-pair``
checks that a playback buffer's two lists send one frame to the sink.
``playback-no-write`` checks the other way: a playback setup word, with bit 10 clear, writes nothing
into the pages of its list. ``tests/unit/test-sgi-video-source.c`` checks the
pattern and the Y4M reader, including a colour frame in each layout.

``preview-window``, ``preview-enable``, ``preview-latch``, ``preview-zoom``,
``preview-offset`` and ``preview-freeze`` take a screendump of the graphics
head to check the preview: the edges against the rectangle, the enable and
its inverse flag, B and C taking their registers one field after the latch,
a zoom, a decimation and both at once, the offsets, the vertical start
having no effect, and a frozen window against a moving source. They run
through the scan-out's overlay compositor (:ref:`sgi-video-io`).

``cadence-playback`` and ``cadence-capture`` walk two queued requests through
the status reads: ``0x23``, ``0x08``, ``0x23``, ``0x08``, with the field
counter stepping once per request, the next request queued on seeing the first
start vertical (two deep), and the end of DMA never in the same read as a
vertical. A request taking one field, so that a buffer of two requests ends
once per frame, is what the video driver needs in capture mode 0 (*software
expectation*; *inferred* for playback).
