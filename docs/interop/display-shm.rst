.. SPDX-License-Identifier: BSD-3-Clause

.. _display-shm:

=========================================
Display protocol version 4 (display-shm)
=========================================

``-device display-shm`` publishes the picture of each graphic console to
local viewer processes over a socket, and takes their keyboard and pointer
back. The picture travels through shared memory: the producer fills a slot,
lends it to a viewer, and takes it back when the viewer says it is finished.
Nothing is sampled for a head unless a viewer is waiting for it.

The producer is the ``origami-display-producer`` crate of the Origami
application (``subprojects/origami-display.wrap``), linked into the SGI GPU
library, so ``display-shm`` needs a build with Rust and cargo. ``ui/display-shm.c``
is the glue: the device and its properties, the heads the consoles and the
SGI scan-out register, the input that reaches the guest, and the wake
handler. The wire is the crate's and the application viewer's; the
protocol's rules are checked by the application's ``display-conformance``
against any producer started with ``x-test``. ``include/ui/display-shm-proto.h``
is the wire's C header for the tests. A viewer of the earlier version 3,
which the SGI machines offered through a machine property, is closed.

All integers are little endian. The producer refuses to start on a
big-endian host.

Starting it
===========

.. code-block:: shell

   qemu-system-mips64 ... -device display-shm,path=/run/user/1000/qemu/d.sock

.. list-table::
   :header-rows: 1

   * - Property
     - Meaning
   * - ``fd``
     - An inherited listening socket, preferred: the launcher owns the path.
   * - ``path``
     - The socket's path. Its directory is made ``0700`` if absent and must
       belong to the user and be writable by no one else. A path that
       answers a connection is in use and is refused.
   * - ``max-viewers``
     - Viewers at once, 1 to 8 (default 4).
   * - ``heads``
     - Rooms for heads in the state region (default: the consoles and
       registered sources, plus 8 spare for devices that realize later, such
       as an SGI machine's default pipe, and four more with ``x-test``).
   * - ``allow-uid``
     - Comma separated user ids, besides the user's own, that may connect.
   * - ``steering``
     - ``auto`` (default), ``on`` or ``off``: offer
       ``qemu.pointer-steering``. ``on`` and ``auto`` both close the loop on a
       head that reports its cursor.
   * - ``shm-prefix``
     - Where macOS names shared memory: ``/`` and a name of up to 18 bytes
       (default ``/dshm-``). Ignored where slots are memfds.
   * - ``max-head-bytes``, ``max-sets-per-head``, ``max-retained-bytes``
     - Largest slot (256 MiB), slot sets per head (3), and memory held for
       slots (1 GiB).
   * - ``x-test``
     - Offer ``qemu.test``, with a test head as head 0 and the
       pattern source its stimuli drive (``ui/display-shm-test.c``).
   * - ``x-gpu-buffers-fault``, ``x-gpu-buffers-fault-after``
     - ``none`` (default), ``allocate``, ``fill``, ``carriage`` or
       ``unusable``: make the lent hardware-buffer kind fail, after that many
       GPU frames (0: at a start point). Read at realize; for tests.

The read-only properties ``frames-sent``, ``frames-acked``,
``frames-replaced``, ``gpu-buffer-failures`` and ``path-fallbacks`` report the
producer's counters, and ``input-seq`` the input events injected.

``vulkan``, ``udmabuf`` (unless ``off``) and ``retire-on-disconnect`` (unless
``held``) are refused until the extensions exist (``udmabuf`` is a viewer
allocating for the CPU, not the GPU frames below). The device wakes on a
descriptor, or on the producer's event on Windows. The keyboard LEDs the guest
shows go to every viewer.

Board GPU images (``linux.dmabuf``, ``win32.handle``, ``macos.iosurface``)
are made and composed by the board through the producer's ``image_new`` and
``compose`` calls: ``dshm_head_set_gpu()`` gives a head its GPU, and the
producer asks for an image of the head's mode when a viewer takes the class.
The Android hardware-buffer kind is the crate's, filled from the head's
frame. Hardware buffers are lent on Android hosts and, standing in as shared
memory, under ``x-test`` elsewhere.

Heads
=====

A head is one graphic console (at most 16384 pixels each way; a larger mode
shows nothing), numbered from 0 in console order; the number of
a removed head goes to the next head added, except a test head's. The SGI scanout is a head whose reference frame is the console's
surface. A console of a 2D device that completes a hardware update before
``qemu_console_hw_update()`` returns (the VGA family, Cirrus, Bochs, ramfb, the
G364, virtio-gpu without GL) is a surface head. Every other graphic console is
announced as ``UNSUPPORTED``, because a listener cannot see when a deferred
update, qxl's, finishes. With ``x-test`` a test head is head 0 and the consoles follow it.

Frames
======

The producer keeps a private reference frame for each head, always equal to
the newest picture ``N``. It never reads a slot. A slot set holds 1 plus the
credits of its viewers slots (2 to 16); a viewer asks for a credit of 1 to 4
in ``HELLO``, the number of frames it may hold at once.

``FRAME`` lends a slot under a lease: an index below the credit and a
never-repeating ``lease_seq``. The viewer ends the lease by storing that
``lease_seq`` into ``released[lease]`` in its feedback region, then sends
``REQUEST`` again if one is outstanding. The producer writes a slot only
while no lease names it.

* A viewer with a request recorded and a free lease is *due* when ``N`` is
  greater than its ``frame_seen`` and than the newest serial lent to it. It
  is served at once, from the reference frame, copying the slot's stale
  lines.
* ``REQUEST`` with ``SAMPLE_NOW`` is answered by a sample that began after
  it, or one that began within a quarter of the head's refresh period before
  it, if no change was recorded after that sample began. A request is not due
  while its sample is incomplete.
* A plain ``REQUEST`` on a head with unsampled changes schedules a sample;
  with none recorded, a source samples nothing. ``N`` rises only if a line
  differs from the reference frame, and on a head's or a mode's first sample.
* At most one ``FRAME`` per viewer and head is unsent: a newer one replaces
  it. Cancelling an unsent ``REGION`` cancels the unsent ``HEAD`` and
  ``FRAME`` messages that name it, and undoes each ``FRAME``.
* After a re-home or a mode change ``frame_seen`` and the last serial lent
  read as 0 until the first byte of a frame from the new set is sent.
* A viewer that disconnects has the slots it was sent retired and replaced.
* ``FRAME`` carries ``input_seq`` in what were reserved bytes: the
  ``INPUT_ECHO`` ``seq`` of the last input event injected into the head's
  console before the sample began, 0 if none, as a producer without it
  writes. It says the event reached the input layer, not that the guest has
  read it, so a latency built on it is a lower bound.

The producer's ``frames-sent``, ``frames-acked``, ``frames-replaced`` and
``input-seq`` are read-only properties of the device, readable over QMP
without ``x-test``. ``frames-sent`` counts a ``FRAME`` when it is queued, so
it includes the replaced ones; ``frames-acked`` counts leases the viewer
released, seen when the producer next reads the release table, which is the
viewer's next ``REQUEST``, so it can trail by one frame per head. They are
totals over all viewers and heads.

Damage is the union of changed lines since the viewer's previous ``FRAME``:
line runs as rectangles, a line bitmap past 64 runs, or the whole frame.
Rectangles span the head's width; the producer does not track columns.

Storage
=======

Class ``shm`` is the one every viewer has; the GPU classes are described
below. On
Linux a slot is a memfd sealed against growing and shrinking and against
further seals; a set the viewer may not write is also sealed against new
writable mappings. ``RW_PIXELS`` gives the viewer a
set of its own that it may write. ``IMPORT_FAILED`` re-homes the viewer:
device lost (once per connection) and representation unsupported re-create
its set, needs-write moves it to a writable set, too-large marks the head
``TOO_LARGE`` for it, and the rest end the session because no other class
exists. A viewer on GPU slots is moved to shared memory instead.

On Windows a slot is an unnamed, pagefile-backed section. The producer
copies the handle into the viewer's process (the socket's peer, found with
``SIO_AF_UNIX_GETPEERPID`` and required to run as the producer's user) just
before the first byte of the ``REGION`` goes out, with only the access the
region allows, and writes the value into the message's last eight bytes. A
message that never started takes its copy back. A closed connection keeps the
handles it started after the viewer's acknowledged count for 60 seconds (at
most 8 connections), and a ``HELLO`` that names ``prev_viewer_id``,
``prev_session_id`` and its taken count is answered with ``ORPHANS``. Only
``path`` listens; an inherited ``fd`` is refused. The socket is not given an
owner-only ACL, so keep it in a directory only the user can write.
A read-only handle stops the viewer mapping a region for write by mistake.
It is not a barrier: a viewer running as the producer's user can open the
producer's process, so it is trusted not to write what it was given
read-only. A viewer closed with input unread sees its connection reset, so
an ``ERROR`` sent just before the close, such as ``LIMIT`` for a full output
queue, can be lost.

``REGION_GONE`` is the producer's last word about a region: it never writes
that slot again and never reuses the id. A viewer's import stays valid after
it, because the operating system keeps the memory while any descriptor,
handle or IOSurface port refers to it; the contents are the last picture the
slot held. The viewer's reference is the only thing that frees it, so a
viewer drops its descriptor, handle or port when it has finished with the
slot. On Windows the producer closes nothing in the viewer's process once the
first byte of a ``REGION`` has gone out. A handle the viewer did not take
(its ``HANDLES_SEEN`` count short of the handles started) is the viewer's to
close. The producer's ``ORPHANS`` is a best effort, not a promise: it keeps a
record for each connection that ended with such handles, at most 8 (the oldest
is dropped), and discards records older than 60 seconds only when another
connection ends, so a ``HELLO`` is not checked against a clock. A ``HELLO``
whose ``prev_viewer_id``, ``prev_session_id`` and process all match a record
is answered once with the handles still open, and the record is then gone. A
viewer that restarted gets nothing, and a handle not claimed that way stays
open until the viewer's process exits.

Wide pixels
===========

A source that carries more than 8 bits per colour on a head can show a viewer
all of them. The viewer sets core feature bit ``WIDE`` (bit 5) in ``HELLO``
only when it can draw ``XB30`` on every storage class it offers, and reads the
bit in ``WELCOME.features`` before it expects a wide head. ``XB30``
(``0x30334258``, DRM ``XBGR2101010``) packs a pixel as
``b << 20 | g << 10 | r``, with bits 31:30 zero; stride and slot sizes are
those of ``XR24``.

Depth is per head and per viewer, and ``HEAD.fourcc`` announces it: ``XB30``
for a viewer that set ``WIDE`` on a head whose source is wide, ``XR24``
everywhere else, as before. A change of depth is a new mode, so
``mode_serial`` rises and the next frame is whole. A viewer that did not set
``WIDE`` never sees ``XB30``. ``IMPORT_FAILED`` with reason
``REPRESENTATION`` on a wide region moves that viewer's head to ``XR24`` for
the rest of the connection; ``SET_STORAGE`` for the head clears the refusal.

An 8-bit viewer beside a wide one on the same head sees the wide words' top
8 bits, so the two pictures agree. With no wide viewer on a head the producer
samples exactly as it does for a source with 8 bits. Cursor images stay
``AR24``; a viewer of a wide head widens them. Lent GPU frames are ``XR24``
for now.

GPU frames (``linux.dmabuf``)
=============================

A head that draws on a GPU lends the images it drew instead of pixels. A
viewer takes them with both halves of an offer: class 2 in its ``HELLO``
storage list, and the extension ``linux.dmabuf`` (version 1, an eight-byte
offer payload of zero flags). The accept carries ``allocator`` 2, the
producer's GPU, and eight bytes of zero flags: **never map a slot**. A viewer
with only one half, or an older one, keeps shared memory.

The first viewer of a head that qualifies gets a set of GPU slots; a later
viewer, and the console surface, keep shared memory. The producer does not say
whether a viewer reads the CPU frame, so a board keeps it current beside the
GPU images. The set holds the newest
picture, the image being drawn and one per credit of the viewer. Each is a
``REGION`` of class 2 with the fd as its handle and a 32-byte payload:
``fourcc``, flags (bit 0, ``GPU_WRITTEN``: no ``DMA_BUF_IOCTL_SYNC`` bracket
is wanted), the DRM format modifier, plane offset, row pitch, width and
height. ``HEAD.stride`` does not describe them.

``FRAME`` is sent when the GPU has finished the image, its fence waited for by
the producer off the display thread, so a viewer needs no wait of its own.
The damage is always the whole frame. ``released[lease]`` means the
viewer's GPU has finished sampling the image, not that the commands were
submitted; only then does the image come back to be drawn. The viewer takes
the image from the producer's queue family and gives it back. ``REQUEST``
with ``SAMPLE_NOW`` is answered by the draw in flight, or the next.

``IMPORT_FAILED`` for a GPU region (reasons 1 to 4, 6 and 7) moves the viewer
to shared memory at once, as does a producer that cannot allocate the images;
``SET_STORAGE`` offers the class again. ``android.ahb`` is the exception: its
producer never moves a viewer to shared memory (see below).

Version 2 names the producer's adapter. A viewer offers ``version_max`` 2 (the
offer payload is still eight bytes) and, if the producer knows its adapter,
is accepted at version 2 with a 48-byte payload: the eight bytes of version 1,
``device_uuid`` and ``driver_uuid`` (sixteen bytes each, as Vulkan's
``VkPhysicalDeviceIDProperties`` reports them for that adapter), then the
render node's ``major`` and ``minor`` as two u32. A viewer on another adapter
leaves class 2 out of ``SET_STORAGE``, or answers ``IMPORT_FAILED`` with reason
``ADAPTER``, and keeps shared memory. A viewer that offers only version 1, and
any viewer of a producer that does not know its adapter, gets version 1 and
its eight bytes.

The producer does not yet learn which formats and modifiers a viewer
imports. It lends a linear XRGB8888 image on its own adapter to any viewer
that offers both halves, and a viewer that cannot import it (another GPU, no
linear import) answers ``IMPORT_FAILED`` and falls back to shared memory.
Listing the viewer's formats and modifiers in ``HELLO`` is left for a later
protocol step.

Bit 1 of ``frame_flags`` is reserved for a sync_file fd on ``FRAME`` that
would replace the producer's wait. Nothing sets it yet.

GPU frames on Windows (``win32.handle``)
========================================

The same offer with class 4 and the extension ``win32.handle`` (version 1, the
offer and accept payloads of ``linux.dmabuf``). A slot is a D3D12 buffer on a
shared heap holding the picture's words, an NT handle copied into the
viewer's process with ``DuplicateHandle`` into the last eight bytes of
``REGION``, as a section is. The viewer opens it with
``ID3D12Device::OpenSharedHandle`` and **never maps it**. The 32-byte payload
is ``fourcc``, flags (``GPU_WRITTEN``), the producer's adapter LUID
(``HighPart`` << 32 | ``LowPart``), the region id of the slot's shared fence
(0 for none), the row pitch in bytes, width and height. A viewer on another adapter sends ``IMPORT_FAILED``
with reason ``ADAPTER``.

Each shared ``ID3D12Fence`` is a ``REGION`` of kind 4 and size 0, sent just
before the slot that names it, with its own handle. Both go away with
``REGION_GONE``. The producer's GPU is already finished when ``FRAME``
goes out, as on Linux, so a viewer waits for nothing; the fence is lent for
the mode that replaces the host wait, once ``FRAME`` carries the value to
wait for. The lease rules are the same as for dma-bufs.

GPU frames on macOS (``macos.iosurface``)
=========================================

The same lending, with class 5: a slot is an IOSurface (``'BGRA'``, the X
byte undefined). A viewer offers class 5 and the extension ``macos.iosurface``
(version 1, eight zero bytes). The accept carries an 80-byte payload:
``allocator`` 2, zero flags, a u64 ``token`` and a NUL-terminated bootstrap
service name the producer checked in for this instance. Never map a slot.

A Mach port cannot ride ``SCM_RIGHTS``. The viewer looks the service up and
sends one complex message, ``msgh_id`` 0x44534d01, with a send-right
descriptor for a receive port of its own and the token as an eight-byte body.
It needs a queue limit large enough for every slot of its set. A wrong or
reused token is ignored. For each slot, the ``REGION`` (class 5, no handle,
the payload of ``linux.dmabuf``'s with modifier and offset zero) goes on the
socket, and once it has been sent the producer sends ``msgh_id`` 0x44534d02 to
the viewer's port: one send-right descriptor, the slot's IOSurface, and a body
of the u32 ``REGION`` id and a zero u32. The two arrive in either order. A
producer whose message would block ends the connection with ``LIMIT``.

``FRAME`` and the lease rules are those of ``linux.dmabuf``, and so is the
host-fence mode: the producer has waited for the GPU before it sends
``FRAME``. A viewer that cannot import a slot answers ``IMPORT_FAILED`` and
is moved to shared memory. Sandboxed viewers need a ``mach-lookup`` exception
for the service name. The ``MTLSharedEvent`` that would replace the wait is
not built.

GPU frames on Android (``android.ahb``)
=======================================

The same offer with class 6 and the extension ``android.ahb`` (version 1, an
eight-byte offer payload of zero flags, accepted with the eight bytes of
``linux.dmabuf`` version 1). A slot is an ``AHardwareBuffer`` of
``R8G8B8A8_UNORM`` pixels, the picture's red, green and blue with alpha set,
so a ``REGION`` of class 6 says ``AB24`` (the DRM name for that byte order)
in its 32-byte payload and the buffer's row pitch in bytes. Never map a slot.

Unlike the desktop classes, no GPU draws these images: the producer's
workers copy the head's reference frame into a free buffer once a viewer has
asked for a frame, and ``FRAME`` follows when the copy has finished, so the
picture is the newest one a worker has finished and its ``serial`` says which.
The viewer's GPU samples the buffer; ``released[lease]`` means it has
finished.

A viewer that accepted ``android.ahb`` is never moved to shared memory, and
it takes a shared-memory slot for a protocol break. When the producer cannot
give it its buffers it ends the connection with ``ERROR`` ``UNSUPPORTED``,
whose text starts ``android.ahb:`` and says why. The reasons are that fewer
buffers than the viewer's credit needs could be made (the text lists each
descriptor tried with its failure), a worker could not lock, write or unlock
a buffer (with the return code), another viewer already has the head's
buffers, the head already has ``max-sets-per-head`` sets, and the viewer
answered ``IMPORT_FAILED`` for a buffer (reasons 1 to 4, 6 and 7). A head that
cannot lend its own picture does not end it: the buffers
are filled from the CPU frame.

The ``ERROR`` can be the first message the viewer reads, before ``WELCOME``.
The producer tries a buffer of write-often CPU usage first and write-rarely
second, each with GPU sampling, and the viewer takes either.

A buffer cannot ride ``SCM_RIGHTS``. After ``WELCOME`` the producer sends one
extension message of local number 1 whose handle is a connected stream
socket, the viewer's end of a pair. A ``REGION`` of class 6 carries no
handle. Its buffer follows on that socket, once the ``REGION`` is queued and
in the same order: the eight bytes ``DAHB`` and the ``REGION``'s id, as
little-endian u32, then the bytes of ``AHardwareBuffer_sendHandleToUnixSocket``,
which the viewer reads with ``AHardwareBuffer_recvHandleFromUnixSocket``. The
two may reach the viewer in either order, and a viewer that does not read the
socket in time has the connection ended with ``LIMIT``. The sockets, buffers
and workers end with the connection.

Input
=====

The first viewer with ``INPUT`` owns input, and ``INPUT_CLAIM`` moves it.
Others' events are dropped. Events apply in order and ``SYNC`` ends a report.
Each button change is a report of its own. Consecutive ``REL`` events of a
head are summed in 64 bits and clamped to +-32767 per axis. A report holds
256 events at most. Motion past 4096 counts per axis, and wheel notches past
64, in 10 ms of guest time are dropped, so a flood cannot overflow the PS/2
model's accumulator quickly. It can still, in about 87 minutes of
continuous maximum flooding: closing that needs a change in the PS/2 model.

Pointer steering
================

``qemu.pointer-steering`` gives a relative-only pointer an
absolute one: ``ABS`` closes a loop on the cursor position the guest
reports, one relative packet in flight at a time. A button during a move
waits, and everything after it waits behind it, until the move ends or the
first entry has waited 150 ms of guest time. ``ABS`` is never queued; it
moves the target. ``REL`` or ``ABS`` for another head ends the move
(``STEER_DONE`` reason 4) after the queue is flushed in order; a mode
change does the same; a reset, an owner change or a disconnect drops the
queue and releases held keys and buttons.

A viewer offers version 1, or ``version_max`` 2 to be accepted at version 2.
The accept payload of version 1 is eight bytes: the offset in the state region
of the 32-byte steering blocks, one per head number, and the block size.
Version 2's is sixteen: ``block_offset``, ``block_stride``, ``heads`` (the
number of blocks) and ``flags`` (zero), all u32. The block itself is the same.
A version 2 viewer is also sent ``HEAD`` flag ``STEERABLE`` (bit 4) on a head
that can be steered; on such a head a block of kind 0 means only that the
guest shows no cursor, and on any other head it still means not steered.
Version 1 stays accepted, with no new ``HEAD`` flag, for at least one
more release; it is removed only after the viewers agree.

``qemu.test``
=============

Offered only with ``x-test`` and only to a viewer that sets the ``TEST``
feature. ``STIMULUS`` changes the test head's picture to a pure function of
a pattern, a seed and a step, so a viewer can compute every pixel it should
see; it also moves and defines the cursor, changes the mode, makes the head
wide (kind 8: an ``XB30`` picture that is each 8-bit channel with two set
bits below it, and black as zero), tells the producer its GPU's adapter
(kind 9: ``arg`` 0 a fixed adapter, 1 an all-zero one, which it must ignore),
sets whether the head can lend GPU images (kind 10: ``arg`` 1 it can, 0 it
cannot) and adds or removes heads. ``CONTROL`` holds the next sample of a head (1,
2), retires the slot of a target's unsent ``FRAME`` (3), makes the next
stimulus mark its lines from a second thread with a pause between the bit and
the flag (4), and holds a target's socket writes (5, 6). Control 9 gives any
host the ``android.ahb`` rule above (``arg`` 1 on, 0 off), and 10 reports that
the head's GPU images could not be filled, as a worker does. ``INPUT_ECHO``
reports each event as it reaches the guest's input layer, and ``STATS``
reports the producer's counters: ten u64 from offset 8 (samples, fills, lines
produced, stored and copied, bytes copied, publishes, frames sent, wake-ups,
retained bytes), then the u32 ``sets`` at 88 and ``max_queued`` at 92, then
two u64: ``frames_acked`` at 96 and ``frames_replaced`` at 104 (the counters
above). A viewer reads ``STATS`` by its length: it only grows by appending.

Not yet
=======

The ``vk.external-memory`` and ``sgi.raw-scanout`` extensions, a fence value
on ``FRAME`` for Windows, an ``MTLSharedEvent`` on macOS, leaving the cursor out
of the picture, horizontal damage extents, a console created after a viewer
connected (it becomes a head, or an unsupported one, at the next connection), and the held-sample ``CONTROL``
for a producer that samples elsewhere than its own thread.
