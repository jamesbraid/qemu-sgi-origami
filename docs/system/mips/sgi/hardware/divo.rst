.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-divo-page:

==================================
DIVO: digital video option board
==================================

Used in the Onyx2 and Origin 2000 (:ref:`sgi-ip27`): the DIVO is an
:term:`XIO` board that takes one XIO slot. The model fits it with
``-device sgi-divo`` and is off by default.

.. seealso::

   Platform pages: :ref:`sgi-ip27`.
   Related parts: :doc:`bridge` is the chip the board's two PCI functions
   sit behind; :doc:`pci-expansion` covers the board family the DIVO
   belongs to; :doc:`xt-digvid` is the other XIO video board the models
   carry; :doc:`at29c040a` is the flash part the DIVO's flash resembles.

The DIVO is a digital video input and output board. It is a
:term:`Bridge` with two PCI functions, called LINC 0 and LINC 1 here, one
per video pipe, and behind each a VIP chip (the PCI id database lists it
as "DiVO VIP"), FPGAs, a flash and a firmware that runs on the board. The
IRIX video daemon talks to that firmware through a mailbox in the LINC's
memory window, so a guest sees nothing of the board without something
that answers the mailbox.

QEMU models the board as ``sgi-divo`` (``hw/mips/sgi/board-pci-expansion.c``)
and each LINC as the PCI device ``sgi-divo-linc`` (``hw/misc/sgi-divo.c``).
The model is a "present, enumerates, opened by the video daemon" model: the
two functions, their config space, the window with its few live registers,
the mailbox, the flash, the packet ring, the status block and the interrupt,
and a firmware *stand-in* that answers the mailbox without running any board
code (see `Firmware stand-in`_). Pipe 1 plays video out: a memory-to-video
transfer completes at the frame rate and its frames go to a file sink (see
`Video out`_). Pipe 0 captures video in: with no source, the model fills the
host's buffers with a picture of its own making (see `Video in`_).

Facts are rated as described in :ref:`sgi-ratings`.

Sources
=======

No specification of the LINC, the VIP or the board's other blocks is
public. The register and window facts come from a read of the shipped DIVO
2.4 IRIX driver and video library. Each is a *software expectation*: it
shows what the shipped software does with the board, not what the chips
are. The model never runs, and ships, no board firmware.

The video path (the status block, the DMA buffers and the packets that
complete them, the control words and the frame time) comes from a second
read of the 2.4 driver and library, made for this model. Each fact below
names where it was seen: the IP27 driver archive
(:src:`divo-driver-ip27-2.4`, offsets in its interrupt, DMA and ioctl
modules) and the video daemon's plug-in (:src:`divo-plugin-2.4`, addresses
in its linked image).
Which packing a transfer uses is the exception: no read settled it, and
the model takes it from the row length, marked *approximation* where it
is used. The packings' own layouts come from the guide's appendix C.

Where each fact was seen, as an offset in the driver archive's module or an
address in the linked plug-in. Interrupt module: the handler that reads the
ring at ``+0x38``, the dispatch on a packet's type at ``+0x1b0`` and the
completion of a DMA slot at ``+0x824``. DMA module: the buffer loop that
builds a descriptor and sends the mailbox words at ``+0x54``. Ioctl module:
the mailbox store, with its consumer-index wait, at ``+0x29c8`` and the
refresh of that index at ``+0x2bec``. Plug-in: the control-word builder at
``0x7d14c0``, the transfer start at ``0x7dab20``, the transfer manager that
sends a stream's buffers at ``0x7dad80`` and the transfer end at
``0x7db330``.

- The *DIVO (Digital Video Option) XIO Board Installation Instructions*,
  108-0173-001, for the slots that take the board.
- The DIVO Option and DIVO-DVC Option release notes shipped with the 2.4
  software, for the part numbers, the ``hinv`` lines and the flash timing.
- Published ``hinv -mv`` listings of boards with parts 030-1046-002,
  030-1305-001, 030-1305-003 and 030-1387-001.

The video-in facts come from a third read, of the board's own firmware
image and the driver and plug-in of the same package; `Video in`_ says how
each is cited.
The size of a capture buffer, the packing groups and the placement of fields in
a frame buffer come from the same read, and the byte layouts of the packings
are the guide's appendix C.

Identity
========

.. list-table::
   :header-rows: 1
   :widths: 42 18 40

   * - Fact
     - Rating
     - Source
   * - The board is an XIO Bridge with two PCI functions of vendor
       ``0x10a9`` and device ``0x0002``, the only ids the driver
       registers for.
     - *software expectation*
     - The shipped DIVO 2.4 IRIX driver (:re:`chips
       devices/divo/README.md#1-identity @a0754035dc21; software
       expectation; software`). pci.ids (pciutils/pciids at
       f56421679d66) names ``10a9:0002`` "Linc I/O controller".
   * - The driver reads the board's ID :term:`PROM` text and accepts the parts
       ``030-1046``, ``030-1305`` and ``030-1387``. A ``030-1046`` board needs
       a three-digit dash number or a revision letter ``C`` or later.
     - *software expectation*
     - The shipped DIVO 2.4 IRIX driver.
   * - A ``030-1046`` board has its second function in PCI slot 1; a
       ``030-1305`` or ``030-1387`` board has it in slot 2. The first is
       always in slot 0. The driver refuses any other pairing.
     - *software expectation*
     - The shipped DIVO 2.4 IRIX driver.
   * - The parts seen in public listings are ``030-1046-002`` (revisions F
       to H), ``030-1305-001`` (revision E) and ``030-1305-003``
       (revision A).
     - *observed*
     - Release notes example and published listings.
   * - The two functions raise INTA, one interrupt each.
     - *software expectation*
     - The shipped DIVO 2.4 IRIX driver.
   * - The board is a plain Bridge; its part number and revision are not
       read by the driver.
     - *inferred*
     - Nothing in the shipped software reads them. The model uses the
       default Bridge revision.
   * - The PCI class code of the LINC is not read by the driver.
     - *unknown*
     - The model reports multimedia video.

``-device sgi-divo,slot=io2`` places the board in an empty XIO slot as other
XIO PCI boards (:doc:`pci-expansion`). The ``product`` property picks
``divo`` (part ``030-1305-001``, revision E, LINC 1 in slot 2; the default)
or ``divo-1046`` (part ``030-1046-002``, revision F, LINC 1 in slot 1). The
barcode is the marked synthetic one the board family builds. The DIVO-DVC
(part ``030-1387-001`` with two ``030-1388`` codec cards) is not modelled; its
product name is refused. The installation guide excludes some slots (not
slot 1 of an Origin 2000 or an Onyx2 rackmount, and not slot 4 of an Onyx2
deskside). The model fits any empty XIO slot, an *approximation*.

Config space
============

.. list-table::
   :header-rows: 1
   :widths: 14 56 30

   * - Dword
     - What the driver does and the model gives
     - Rating
   * - ``0x04``
     - The driver ORs ``0x6`` in: memory space and bus master enable.
       Standard command register.
     - *software expectation*
   * - ``0x10``
     - Base of a 128 MiB memory window. LINC 1's base must be exactly
       LINC 0's plus ``0x8000000``, or the attach fails. The model has
       a 128 MiB 32-bit memory BAR here; the guest's allocator places it.
     - *software expectation*
   * - ``0x14``
     - Not a BAR. The model has none there, so it reads 0 and a write is
       dropped. The consumer index is in the status block, not here (see
       `Status block`_).
     - *software expectation*

Window map
==========

Offsets are bytes from the base of one LINC's window. The model keeps every
offset not listed below as plain storage, as the shipped software expects,
and that includes the one-off setup writes the driver makes. Accesses are
made through the Bridge's translated window, which IRIX uses for a base too
large for a device window. Software maps it asking for word values (the
Bridge's memory swap bit clear), an *inferred* choice from the one other
board that uses it. At that setting a 32-bit access is the same at the
device whatever the swap, and only a byte or halfword access differs.

.. list-table::
   :header-rows: 1
   :widths: 24 46 30

   * - Offset
     - Behaviour
     - Rating
   * - ``0x4400000`` + n * ``0x10000``, n = 0 to 31
     - Mailbox slot n, one 64-bit command word per store (see `Mailbox`_).
     - *software expectation*
   * - ``0x4c00800``
     - Reads ``0x000810a9``; the boot-mode sequence refuses a board that
       does not return it. The value looks like vendor ``0x10a9``,
       device ``0x0008``. The model ignores a write here.
     - *software expectation* for the value, *inferred* for the meaning
   * - ``0x4c00804``, ``0x4c0080c``, ``0x4c00f10``
     - Written once in the boot-mode sequence. Plain storage.
     - *software expectation*
   * - ``0x7800000``
     - LINC control. Plain storage except bit 6, which reads 0. The
       driver reads bit 6 after a release from reset and treats 1 as
       "still coming up".
     - *software expectation* for the use, *inferred* for the meaning
   * - ``0x7800018``
     - LINC status and acknowledge (see `Interrupt`_).
     - *software expectation*
   * - ``0x7800008``, ``0x7800020``, ``0x7800100`` to ``0x7802008``,
       ``0x781000c``
     - Control, interrupt-control, byte-bus and LED words the driver writes
       or read-modify-writes. Plain storage; the model does not mask the
       interrupt by bits 21:20 of ``0x7800020``.
     - *software expectation* for the accesses, *approximation* for the
       storage
   * - ``0x5000000`` to ``0x5000608``, ``0x7000040``, ``0x7400040``,
       ``0x7e08000``, ``0x7e08004``
     - Reached by the driver or through firmware reads. Plain storage.
     - *software expectation*
   * - ``0x7c00000`` to ``0x7c7ffff``
     - The flash (see `Flash`_).
     - *software expectation*
   * - Any other offset
     - Plain storage across the 128 MiB. The diagnostic ioctls read a
       word at a caller offset, which the storage answers.
     - *software expectation*

Interrupt
=========

The LINC raises INTA when the firmware has posted a packet. The model keeps
one pending bit, bit 20 of ``0x7800018``: it is set when the stand-in posts a
packet, drives the PCI interrupt line, and is write-1-to-clear. The handler
writes ``0x100000``, reads the register back and repeats while bit 20 stays
set (*software expectation*); a clear with a packet still unposted drops the
line, and a later packet raises it again. A write of ``0x300000`` clears bits
21 and 20 together. Bit 21 is the firmware-panic flag; the model never sets
it (*software expectation* for the use, *inferred* for the name). Other bits
of the register are plain storage.

Mailbox
=======

The host sends commands as 64-bit words in a 32-slot ring and reads the
board's consumer index from the status block before each store
(*software expectation*). The opcode is the top six bits of the word.

.. list-table::
   :header-rows: 1
   :widths: 14 56 30

   * - Opcode
     - Use and what the model does
     - Rating
   * - ``0x00``, ``0x02``
     - Board write of a byte or a word: the board address is bits 57:32 and
       the data the low bits. Accepted and dropped.
     - *software expectation* for the words, *approximation* for the drop
   * - ``0x03``
     - Control word: the control index is bits 57:52 and the value the low
       16 bits (32 for the event mask). The model keeps the last value of
       each index and acts on five: 0 (frame width in pixels), 1 (lines in a
       field), 2 (dwords in a row of memory), 6 (capture type) and ``0x13``
       (video DMA), all described in `Video out`_. The host also sends
       ``0x15`` (an event mask) and others; they are stored and have no
       effect, so no event packet is ever sent. The bits of a ``0x13``
       word above bit 1 hold stale address bits, which the model ignores.
     - *software expectation* for the word and the five indexes, *unknown*
       for the others
   * - ``0x09``
     - Announces the packet ring base in host memory. The shipped
       text describes it both as the second 4 KiB half and, elsewhere, as an
       8 KiB ring. The model takes the address as the ring base and
       restarts the ring at entry 0.
     - *software expectation* for the opcode, *unknown* for the extent
   * - ``0x0a``
     - Ring entry count, ``0x40``. Accepted.
     - *software expectation*
   * - ``0x0b``
     - Index of the last packet the host consumed. The model sets its next
       entry to the one after it, unless that entry holds a packet the host
       has not consumed yet: the report is sent before the host reads
       packets the board posted since, and rewinding onto one would drop the
       next packet. A report stale by two or more entries names a free entry
       and still rewinds the board (a limitation). A guest restart that
       hung after four packets were dropped at entry 0 did not recur with
       this rule, which does not show the rewind to be its only cause.
     - *software expectation* for the opcode, *inferred* for the use and
       for the report trailing the board's packets
   * - ``0x0c``
     - Base of the host's 16 KiB packet buffer, which holds the status
       block. The ring base announced by ``0x09`` is 8 KiB above it, as
       the host's own layout says. The model keeps the address and writes
       the status block there (see `Status block`_).
     - *software expectation*
   * - ``0x0d``
     - The host-to-board clock offset. Accepted.
     - *software expectation*
   * - ``0x10``, ``0x11``, ``0x12``
     - Read a byte, a halfword or a word at a board address (bits 25:0).
       The firmware does the load of that width and refuses an unaligned
       halfword or word with code 14 (see `Video in`_). The library sends
       ``0x10`` and ``0x12``, and no caller of ``0x11`` was seen. The
       model replies to all three and logs a halfword read with
       ``LOG_UNIMP`` (see `Firmware stand-in`_).
     - *software expectation*
   * - ``0x20``
     - Block send: a count of command words (at most 127) and a scratch
       slot 0 to 3, and a DMA address of the block. The words are the
       host's other command words, one per 8 bytes, and the model runs
       each as if it had come alone, so a control word in a block counts.
       The completion packet follows.
     - *software expectation*
   * - ``0x21``, ``0x24``
     - Video DMA buffer for slot 0 and slot 1: a page count in bits 57:49
       and the DMA address of the buffer's descriptor (see `Video out`_).
     - *software expectation*
   * - ``0x23``, ``0x25``, ``0x27``, ``0x28``
     - Packer or FPGA data block load: a DMA address.
     - *software expectation*
   * - ``0x26``
     - Abort of the video DMA, sent when a transfer fails. The model drops
       the queued buffers and stops.
     - *software expectation* for the use, *inferred* for the name
   * - Any other
     - Logged with ``LOG_UNIMP`` and dropped.
     - *approximation*

The DMA address in a word is ``address >> 7`` in bits 40:0 and
``address >> 56`` in bits 47:41, which holds seven of the address's top
eight bits (*software expectation*). Address bit 63 is therefore lost. The
model sets it (*inferred*): a widget on a :term:`Crossbow` has a number from
8 to 15, so bit 63 is always set, and the host's first ring announcement
carries ``0x10`` there, the low seven bits of the top byte ``0x90`` that the
same host's other DMA to the :term:`Hub` uses (widget 9).
Blocks are 128-byte aligned (*software expectation*).

The model's consumer index after each word is that word's slot, as if the
board drained the ring at once. The host treats the ring as full when its
next index equals the index it last read, so an index that tracks the last
slot written never blocks it (*inferred*).

The same index also arrives as an interrupt packet, type ``0x01000000`` with
the slot in word 1, which the host copies to a shadow and uses to wake a
writer that is waiting for room (*software expectation*). The model sends
one after every word except opcode ``0x0b``, whose own packet would
set off an endless exchange (*approximation*).

The host sends ``0x0c`` and ``0x0a`` before it announces the ring
(*software expectation*), and the stand-in answers each with that packet.
With no ring to write to, the model drops it and logs ``LOG_UNIMP``
("packet 0x1000000 before the host announced the ring") when its 100
microsecond reply timer runs out first; otherwise the announcement discards
it unlogged, so a boot may log it, depending on the timer. Nothing in the
host code read for this page uses such a packet. What a real board does with
a word it would answer before it has a ring is *unknown*; the drop is
*inferred*, since the board has no address to write to.

Status block
============

The host zeroes a 16 KiB buffer, announces its base with opcode ``0x0c`` and
the ring 8 KiB above it with ``0x09`` (*software expectation*). Before it
stores a mailbox word the host compares its next slot with the consumer
index it last saw and, when they are equal, reads the index again from dword
``0x14`` of that buffer, at most 200 times at 5 ms, then gives up with "the
firmware is not updating" and fails the store (*software expectation*). Two
doublewords at ``0x00`` and ``0x08`` are the board's clock and its frame
counter, which the host reads twice until both reads agree when a guest asks
for the time of a frame (*software expectation*).

The model writes the status block with the PCI DMA path, as it writes the
ring: the consumer index after every mailbox word, and the two doublewords at
each frame time of a running video stream. The clock is the virtual time in
nanoseconds, the unit being *inferred*: the host adds its own offset and
converts the sum as a time in nanoseconds. Before this model kept the index
in the status block it answered a config dword and the host's own wait never
saw it change; a guest that sent 32 words stalled at the wrap to slot 0 and
failed with that message, which is what a guest run showed.

Flash
=====

The flash is 512 KiB with the identification ``0x1fa4`` (Atmel part
``0x1f``, device ``0xa4``), 256-byte sectors and a toggle-bit status
(*software expectation*). It resembles the AT29C040A (:doc:`at29c040a`),
but its erase sequence is not one that data sheet defines, so the exact part
is *unknown*.

The model's flash is a byte array that starts erased (all ones) and takes
the command sequences the shipped library uses, each opened by the unlock
cycles ``0xaa`` at ``0x5555`` and ``0x55`` at ``0x2aaa``:

- ``0x90`` at ``0x5555`` enters identification mode, where a
  halfword read at 0 gives ``0x1fa4`` (*software expectation*); the model
  splits it as ``0x1f`` at offset 0 and ``0xa4`` at offset 1 (*inferred*,
  from the part's data sheet); ``0xf0`` leaves it.
- ``0xa0`` at ``0x5555`` loads one 256-byte sector: the next 256 bytes
  written take effect at once.
- ``0x80`` at ``0x5555``, the two unlock cycles again, then ``0x30`` at a
  sector erases it to ones. Further ``0x30`` writes erase further sectors
  until ``0xf0`` or another command, as the library erases several
  sectors after one prefix (*software expectation*). No whole-part erase
  is modelled.

Both a program and an erase finish at once: a poll sees the written byte,
or ``0xff`` with bit 3 set and a steady bit 6 after an erase. That is an
*approximation* of a part that needs milliseconds. The shipped software
compares the status bits as the data sheet describes the toggle (*software
expectation*).

The video library keeps ten flash sections in step with files shipped with
the software, checking each section's header, and burns any that differ
(*software expectation*). The board's firmware and FPGA images are
vendor software and the model holds none, so the flash starts erased and
the library burns every section on its first start, which the release notes
time at about 45 seconds a board. That is what a blank part does and is
the *approximation* chosen over shipping vendor images. The flash does not
persist across runs.

Packet ring
===========

Each LINC has a 64-entry ring of 128-byte entries in host memory, 8 KiB in
the second half of a 16 KiB buffer. At release from reset the driver writes
``0xffffffff`` to the dword at entry offset ``0x78`` and 0 to the dword at
``0x7c`` of every entry. An entry is valid when its dword at ``0x7c`` is
non-zero, which the board writes last; word 0 is the type. The host reads
from the entry after its saved index and stops at the first invalid one
(*software expectation*). The model writes its packets with the PCI DMA
path, as 32-bit little-endian words that a Bridge DMA window without byte
swapping delivers as the host's word values (*inferred*), starting at entry 0
after the ring is announced (*inferred*: the host's initial saved index is
not stated). A packet whose slot is still valid is held, with the packets
behind it, until the host reads the entry; the model looks every millisecond
and logs the first hold with ``LOG_GUEST_ERROR`` (*inferred*: the host
reports what it consumed, which is how a board knows its ring is full, and a
lost completion leaves the host waiting on a semaphore that only a
completion releases). The model holds up to 128 packets and drops later
ones. A host that announces the ring again has zeroed it first, as at reset,
so the model starts at entry 0, does not clear entries itself and discards
every reply still waiting, held for a full ring or not (*inferred*: the
host's ring is zeroed before every announcement, and those replies answered
the old ring). A reset discards them too.

Video out
=========

A memory-to-video transfer, as the shipped video library runs it, is a
stream of buffers. The host starts the stream with control word ``0x13``
(bit 0 set), sends each buffer in turn and sends bit 0 clear when it has
sent the last one, without waiting for the buffers to play out. It then
waits for the completion of each buffer it sent. All of this is *software
expectation*.

Each buffer is a descriptor in host memory and a mailbox word, opcode
``0x21`` for the first buffer slot and ``0x24`` for the second, the host
alternating between them. The word carries the descriptor's DMA address like
a block (see `Mailbox`_) and the number of 16 KiB pages in bits 57:49. The
descriptor has a 0x50-byte header, whose first dword is the length in dwords,
whose dwords at ``0x44`` and ``0x48`` are the descriptor's own address and
whose dword at ``0x4c`` is a checksum, and then one doubleword for each page: the
page's bus address as the host's DMA call returned it. IRIX hands the board
a 64-bit address for every buffer page, with the hub's top nibble in the
doubleword and the page's low 32 bits unchanged, including pages above 2 GiB
(a *software expectation*, seen in a model guest run from the values the
IRIX 6.5.23f IP27 kernel's bus-address translation returned at ``/unix``
address ``0xc0000000000e3414``). The model also maps an entry with a zero high
word through the Bridge's 32-bit direct window, though no guest has been seen
to produce one (*approximation*; the Bridge's direct-map decode is the model's
basis). The board completes a buffer
with a packet of type ``0x8000`` whose word 1 is the slot (0 or 1), words 2 and
3 the board clock and words 4 and 5 the frame counter, high word first
(*software expectation* for the fields' use, *inferred* for the units).
The host's loop stops when it has sent as many buffers as it was asked for and
waits for each slot's completion before it frees the descriptor, and it does
not send a third buffer until the first has completed.

The pixels are the pages' bytes in the order they have in host memory. The
Bridge's DMA window delivers each dword of them reversed, so the model puts
each dword back (*inferred*; a guest run with a known picture showed it).

What the host tells the board about a frame is four control words, read
from the plug-in's memory-node control routine (:src:`divo-plugin-2.4`, at
``0x7d8100`` in the older numbering that `Video in`_ explains, the size
routine at ``0x7d63a0``): word 0 is the width in pixels, word 1 the
lines in a field (243 or 288), word 2 the dwords in a row of memory and
word 6 the capture type. Word 2 is the packing's dwords for each smallest
group of pixels times the width over the pixels in a group, which is
width times bits a pixel over 32: 360 for 720 pixels at 16 bits, 540 at 24
bits and 720 at 32. Both 360 and 540 were seen from guests, the first from
``memtovid`` and the second from Inferno 6.2.5 (*software expectation*).
The capture type is 1 for a frame of both fields, whose word 1 is half the
buffer's lines, and other values for one field of word 1's lines. The model
plays a frame of both fields only for type 1 and one field otherwise, and
a reset sets type 1 on pipe 1 and 4 on pipe 0. A function made without a
``pipe`` property is pipe 0, so it resets to field mode, not frame mode. On
pipe 0 the type decides what a capture writes (`Video in`_). The other values
are an *approximation* (4 is the value the host writes when
it is asked for 0 and for 4, and the firmware takes it as one field, see
`Video in`_).

The host chooses the packing among the 51 of the plug-in's table, at
``0x7e4af8``, each named as the packings of the owner's guide, appendix C
(007-3524-004, tables C-1 and C-2): from 8 to 64 bits a pixel, RGB and YCbCr,
4:4:4, 4:2:2 and the DV forms, and the reversed ``R`` order of each. It
does not send the packing to the board. The board learns it only from the
packer microcode the host loads with opcodes ``0x23``, ``0x25`` and ``0x27``,
the file named for the packing under ``/usr/dmedia/ucode/DIVO/`` and the
vendor's. The model keeps no copy and recognises none, so it cannot know the
packing. It reads it from the row length of control word 2, and plays three:

- 16 bits a pixel as ``VL_PACKING_R242_8``, bytes Cb, Y, Cr, Y, the common 4:2:2
  packing (guide figure C-6; *established* for the layout, *approximation*
  for choosing it by the row length);
- 24 bits a pixel as ``VL_PACKING_444_8``, bytes R, G, B (figure C-11);
- 32 bits a pixel as ``VL_PACKING_4444_8``, bytes R, G, B, A (figure C-14),
  the alpha ignored.

The two RGB ones are *approximation*: the model takes the memory to hold
RGB, as the guide's RGBA colour space, not YCbCr in the same packing, which
the host chooses with ``VL_COLORSPACE`` and the board never reports. A host
that sends a 24-bit YCbCr frame gets the wrong picture. The board converts
the memory's colour space to the video format's, when they differ, with a
transcoder (the guide, chapter 1 and appendix D, and the plug-in's colour
set-up at ``0x7dbdc0``, which writes the matrix); the model converts RGB to
the limited-range BT.601 YCbCr the sinks hold with the matrix of the guide's
appendix D and the average of each pair's chroma, so the sink's chroma
is an *approximation* of the board's filter. Any other row length, and any
other number of pages than the frame needs, is completed and not played,
with ``LOG_UNIMP``. The other packings, 10-bit and 12-bit ones, the 16-bit
words with padding and the DV forms, are not modelled.

The frame rhythm is the model's: with the stream started, a frame time
passes (1001/30000 s for 243 lines, 1/25 s otherwise, *approximation*), the
first queued buffer, if there is one, is played and completed, and the frame
counter, which starts at 0 with the stream, goes up by 2 for a frame and by
1 for a field, as the firmware's count does. The page for a
buffer is read when its frame time comes, not when the host queued it. A buffer queued before the start word waits and plays from it. A frame
whose width or line count is not valid is completed and not played, with
``LOG_UNIMP``. A
stop lets the queued buffers finish and then ends the stream; the abort
opcode drops them and ends it at once (*approximation*: the shipped host
sends the abort only after an error). A third buffer, which the host
does not send, is dropped.

Where the frames go. A DIVO board has one ``out-sink`` link for each pipe on
the board and on each LINC: ``out-sink`` for LINC 0 (pipe 0) and
``out-sink1`` for LINC 1 (pipe 1). The shipped video library plays out on
pipe 1 (`Video in`_), so a guest's playout is recorded with
``-device sgi-video-file-sink,id=rec,path=...`` and
``-device sgi-divo,slot=io2,id=divo,out-sink1=rec``; ``out-sink`` never
receives a frame, since pipe 0 captures (`Where the model differs`_), and a
LINC 0 made with one logs that with ``LOG_UNIMP``. The sink is the one the
DM2 uses
(:ref:`sgi-video-io`): a Y4M file, the raster and ``F30000:1001`` in the
header, one ``FRAME`` for each buffer played. Without a sink the stream still
completes and the frames are dropped. A guest run played a known picture and
a 20-frame clip, one frame to a transfer, and the file held the pictures.

Inferno 6.2.5's output thread sends its buffers to the second transfer
manager, which plays on pipe 1, so its output reaches ``out-sink1``, not
``out-sink`` (*inferred* from which sink received the frames; the library's
choice of pipe 1 for a playout agrees).

Video in
========

The board takes a 10-bit CCIR 601-2 serial digital input to memory. The
owner's guide (007-3524-004, the revision checked here, copyright 2000;
the page numbers below are its own) describes it only as the video library presents it. It
gives no register, mailbox word or packet of the board, so what a capture
sends to the board and what comes back is not settled by it. The model has
no video input of its own: pipe 0, the capture direction, fills each buffer
with a picture of its own, or with a host file's frames if an ``in-source`` is
linked (`Video in`_), and completes it as the firmware does (`Where
the model differs`_).

Where the picture comes from. A DIVO board has one ``in-source`` link, and so
has the LINC of pipe 0; only pipe 0 reads it, and a LINC 1 made with one logs
that with ``LOG_UNIMP``. The source is the one the DM2 uses
(:ref:`sgi-video-io`): ``-device sgi-video-file-source,id=clip,path=in.y4m,
lockstep=on`` and ``-device sgi-divo,slot=io2,id=divo,in-source=clip``. The
source reads a Y4M file of 4:2:2 video (``C422`` or ``C422p10``; convert
4:2:0 first, for example with ``ffmpeg -pix_fmt yuv422p``). This is a host
convenience and changes no register or packet of the board. These choices
are the model's, an *approximation* each:

- A buffer takes the source's next frame, as the capture's controls ask: a
  frame capture takes one frame, a field capture takes the two fields of a
  pair from one frame. The file's frame rate and its interlace flag are not
  used; the board's time base sets when a buffer completes, and the frame's
  rows are taken as woven.
- The raster must be the capture's: the width in control word 0 and twice the
  line count of a field. Any other raster, and a source with no frame, fails
  the capture with the failure packet and a ``LOG_UNIMP`` line, and the
  buffer is left alone (a frame that does not fit is still used up). A file that ends does that after its last frame
  unless the source has ``loop=on``.
- A field takes the rows the placement rule gives its count (`Fields, rows
  and lines`_), line ``k`` of a field being row ``2k`` or ``2k + 1`` of the
  frame. A 10-bit file is cut to its top 8 bits first; the packings then
  take them as they take the ramp's.
- The source goes back to its first frame when a stream starts and at reset,
  so a capture always begins at the file's first frame.
- ``lockstep=on`` makes the board wait for a frame that is not read yet;
  without it a first buffer can find no frame and fail.
- A saved machine with an ``in-source`` carries the source's place, and the
  machine that loads it needs the same source linked. Without ``lockstep=on``
  or a seekable file the place can be a frame out.

What the guide states about the input:

.. list-table::
   :header-rows: 1
   :widths: 60 14 26

   * - Fact
     - Rating
     - Source
   * - Two connectors, IN LINK A and IN LINK B, take 10-bit CCIR 601-2
       serial video, as SMPTE 259M component video with SMPTE 272M embedded
       audio and SMPTE 266M DVITC. Both inputs are autophased.
     - *established*
     - Guide, chapter 1, table 1-1 (page 7).
   * - In 4:4:4:4 mode link A carries Y and the Cr and Cb of the
       even-numbered samples and link B carries alpha and the Cr and Cb of
       the odd-numbered ones. In 4:2:2:4 mode link A carries Y, Cr and Cb
       and link B alpha only.
     - *established*
     - Guide, chapter 1 (page 9).
   * - A board has two independent pipes, each with its own R4650
       processor and SDRAM. The features list names encoding through the
       in pipe and decoding through the out pipe, and each pipe has its own
       input and output trigger pairs.
     - *established*
     - Guide, chapter 1 (pages 3 and 5).
   * - The video library offers one source node on the board, and a
       capture path joins it to a memory drain node. A path's nodes, not
       the board, give a transfer its direction.
     - *established* for the node, *inferred* for the direction
     - Guide, chapter 2 (pages 19 and 20).
   * - Buffers are digital media buffers, not the older ring buffers.
     - *established*
     - Guide, chapter 1 (page 18).
   * - The video source's timing is read-only and is 525-line CCIR 601
       (13.50 MHz, 720 by 486) or 625-line CCIR 601 (13.50 MHz, 720 by
       576). Its format is 4:2:2:4 or dual-link 4:4:4:4.
     - *established*
     - Guide, chapter 2, tables 2-1 and 2-2 (pages 23 and 26).
   * - The memory drain takes a capture type (fields, interleaved frames
       or non-interleaved frames), a colour space (full-range RGB,
       CCIR 601, RP 175 or full-range YUV), a packing from appendix C, a
       size and offset inside the raster, and a compression of none or Rice
       (with its precision and sampling). The DIVO-DVC adds DV and DVCPRO,
       and the guide's text on compression names DVCam as well.
     - *established*
     - Guide, chapter 2, tables 2-1 and 2-2 (pages 23 to 26).
   * - The memory interface supports all four colour spaces and the video
       interface only RP 175 and CCIR 601-2, with a transcoder between.
     - *established*
     - Guide, chapter 1 (page 10).
   * - Appendix C draws the byte order of each packing in memory. Figure
       C-6 (``VL_PACKING_R242_8``, 16 bits, the most common 4:2:2
       packing), C-11 (``VL_PACKING_444_8``, 24 bits) and C-14
       (``VL_PACKING_4444_8``, 32 bits) are the three the model plays.
     - *established*
     - Guide, appendix C (pages 87, 90 and 92).
   * - Field 1 or 2 is told by the F bit (bit 9) of the XYZ word of the
       EAV and SAV sequences, 0 for field 1 (the odd field) and 1 for field
       2. A field dominance control says which field boundary starts a
       frame. A 525-line field has 243 active lines and a 625-line field
       has 288.
     - *established*
     - Guide, chapter 2 (pages 32 and 33).
   * - Vertical interval time code is always extracted from each captured
       field and handed to the application as buffer information with the
       buffer, with a flag for validity. A control selects closed-caption
       extraction.
     - *established*
     - Guide, chapter 2 (pages 24 and 39).
   * - A video source can take its signal from the board's own output pipe
       (a loopback control), and a transfer can wait for a trigger (a GPI
       line, a time code or a media stream count).
     - *established*
     - Guide, chapter 2, table 2-2 (pages 24 and 26).
   * - The eleven events are sync lost, stream started, stream stopped,
       sequence lost (a field or frame dropped), control changed, transfer
       complete, transfer failed (the DMA is aborted), the even and the odd
       vertical retrace, a device event and transfer error (a field may be
       invalid, including an EDH error). Transfer complete and sequence
       lost report the media stream count.
     - *established*
     - Guide, chapter 2, table 2-3 and reporting (pages 40 and 42).

The guide gives only the host's side of a capture. The board's side comes
from a read of the 2.4 board firmware image (:src:`divo-firmware-2.4`), the
IP27 driver archive (:src:`divo-driver-ip27-2.4`) and the video plug-in
(:src:`divo-plugin-2.4`), below. By the rating guide, what the
firmware's code does is a *software expectation*: it shows what the board's
processor runs and what the host relies on, not what the chips are, and
nothing here was seen on a board. Firmware addresses are virtual addresses
in its one load segment, plug-in addresses are in its n32 image linked at
``0x5ffc0000``, and driver offsets are in the module that holds the
routine. The plug-in addresses given elsewhere on this page are these
minus ``0x5f810000``: the colour set-up is at ``0x7dbdc0`` there and
``0x5ffebdc0`` here. It is the same code at a different base (*inferred*).
No second plug-in is held, so a relink with the same layout is not
excluded.

Pipe and direction
------------------

Direction belongs to the pipe, not to a mailbox word: the host never says
which way a buffer goes. Pipe 0 (LINC 0) is the input pipe and pipe 1
(LINC 1) the output pipe (*software expectation*). Four places agree:

- The firmware reads bit 0 of window offset ``0x05000004`` once at start
  (:src:`divo-firmware-2.4 0x8000b754, 0x8000b760`): set makes the pipe an
  input pipe, clear an output pipe. Its own assertions fix the direction
  value at 0 for input and 1 for output (:src:`divo-firmware-2.4
  0x80002478, 0x80007608, 0x8000aab4`). One firmware image serves both
  pipes, so this strap is what tells them apart (*inferred*). What the
  strap is in hardware is *unknown*.
- The driver gives the first function the role value 1 and the second the
  role value 2, and keeps a flag word per pipe whose bit 0 marks an input
  pipe (:src:`divo-driver-ip27-2.4 0x788 to 0x798` in its initialisation
  module). Its error report says "input" when the bit is set, and its DMA
  set-up and completion code take their input branches from it.
- The library's path set-up gives the memory node of a capture path, one
  with a video source node, pipe 0, and that of a playout path, one with a
  video drain node, pipe 1 (:src:`divo-plugin-2.4 0x5ffe3094, 0x5ffe4230,
  0x5ffea04c to 0x5ffea164`). It sends the driver 0 or 1 as the
  pipe to match.
- At start the library reads bit 7 of window offset ``0x07e08000`` on each
  pipe and uses it to choose between two variants of the packing
  microcode it loads (:src:`divo-plugin-2.4 0x5ffe0444 to 0x5ffe0494,
  0x5ffe5e70`). It also uses that bit to place the source node: with
  the bit set on pipe 0 the source node takes pipe 0, with it clear pipe 1,
  and the drain node the reverse (:src:`divo-plugin-2.4 0x5ffe30d4,
  0x5ffe3258, 0x5ffe424c to 0x5ffe42a4`). That the set variant packs video to
  memory and the clear one unpacks it is *inferred* from the pairs of
  variants the package holds. What the bit is in hardware is *unknown*.

The library's start-up makes three opcode-``0x10`` reads, which are byte
reads, on each pipe: ``0x07e08000``, of which bit 7 is the only bit it
acts on, ``0x05000004`` and ``0x07e08004``.
It writes bits 2 to 4 of ``0x05000004`` back as a byte, keeping bit 0,
which is the firmware's strap and not something the library tests. Bit 3
of ``0x07e08004`` is tested later, at source set-up. Nothing compares an
answer with a constant: an all-zero and an all-ones answer both let the
library finish (*software expectation*).

Starting a capture
------------------

The host starts a capture with the words it uses for playout, in this order
(*software expectation*):

- Stream set-up, batched in block sends. Control word 3 is the video
  standard (0 for 525-line, 1 for 625-line), 0 the width, 1 the lines in a
  field, 2 the dwords in a row of memory, 4 the compression and 6 the
  capture type. The library also sends source controls at indexes
  ``0x05``, ``0x07``, ``0x0c``, ``0x10``, ``0x14``, ``0x16`` and ``0x19``,
  whose input settings are *unknown*, and writes the colour matrix as word
  writes to board addresses ``0x07e00050`` and ``0x07e00054``. The
  firmware keeps only controls 0, 1, 2, 4, 6 and ``0x13`` as the words that
  move a transfer (:src:`divo-firmware-2.4 0x80006108`).
- Packer microcode, by the block loads ``0x23``, ``0x25`` and ``0x27``,
  once for each change of packing.
- The start word, control ``0x13`` with bit 0 set, before the first buffer.
  The driver sets bit 1 as well when an argument of its DMA call is
  non-zero. The firmware reads only bit 0, and what bit 1 means is
  *unknown*.
- One word for each buffer: ``0x21`` for slot 0 and ``0x24`` for slot 1,
  alternating, with the page count in bits 57:49 and the descriptor's
  address as for playout (`Video out`_). The driver takes the buffer empty
  from the media pool, and the board writes the frame into its pages. It
  waits for a free block when the pool is empty.
- The stop word, control ``0x13`` with bit 0 clear, when the requested
  number of buffers has been sent (a count of 0 means run until stopped).
  The abort word ``0x26`` follows a DMA error.

An input descriptor has a four-dword header, ``{0, the descriptor's own
address high, its address low, checksum}``, and then a doubleword for each
16 KiB page from offset ``0x50``, as for playout. The playout header
differs (`Video out`_). The layout is a *software expectation*; the
checksum is not described here.

The capture type, control word 6, is 1 for an interleaved frame and 4 for
one field (*software expectation*):

- The firmware's control store keeps any 16-bit value written there
  (:src:`divo-firmware-2.4 0x80006674`). Its sizing treats every value
  other than 1 as a field (:src:`divo-firmware-2.4 0x8000d73c to
  0x8000d784`), and its transfer start for an input pipe panics on a
  value other than 1 or 4 (:src:`divo-firmware-2.4 0x8000cb2c to
  0x8000cdd4`).
- The reset value is 4 on the input pipe and 1 on the output pipe
  (:src:`divo-firmware-2.4 0x8000b84c, 0x8000b850, 0x8000b858 to
  0x8000b85c`). The model resets it the same way, by the pipe number of
  each LINC (`Video out`_).
- The library accepts 0, 1 and 4, sends 4 for its own 0 (:src:`divo-plugin-2.4
  0x5ffe86a8, 0x5ffe8c7c`), and rejects 2 and 3 and every other value
  with return code 2.

Two more control words decide what a capture writes (*software expectation*).
Word 7 is the field dominance, 0 or 1: the firmware keeps it and sets bit 7 of
the window byte ``0x07e08008`` from it (:src:`divo-firmware-2.4 0x8000a7ac`).
Word 10 is the SDTI mode, 0, 1 or 2, which the firmware keeps as its own
mode (:src:`divo-firmware-2.4 0x800092ac to 0x80009560`); modes 1 and 2 move
the line windows (`Fields, rows and lines`_). The plug-in sends word 10 for
its control number ``0x4d``, which is the SDTI mode and not a raster mode; the
name is *inferred* from the control's error text. The plug-in refuses any rate
but the full one, 60 for 525-line and 50 for 625-line, halved in frame mode,
and takes an x offset of 0 or more and a y offset of -6 or more, which it adds
to the windows (:src:`divo-plugin-2.4 0x5ffe8100`). Changing the capture type
resets the lines to 243 or 288 for type 4 and 486 or 576 for type 1, so a
host sets the type before the size. The size control sends the width as word 0,
half the height as word 1 for type 1, and the row size as word 2.

The size rule, for uncompressed video: the firmware panics if the page
count in the buffer word differs from the count it works out from its own
controls (:src:`divo-firmware-2.4 0x8000c3b8, 0x8000c408`). The transfer
size is the lines in a field times the dwords in a row times 4 bytes,
doubled for a frame (:src:`divo-firmware-2.4 0x8000d700`), and the count is
that size in 16 KiB pages. The driver's count is the buffer's byte count
over 16384, rounded up, for a buffer of at most ``0x32a000`` bytes
(*software expectation*). How the firmware rounds its own count for this
check is *unknown*. Compression word 0 as the uncompressed case is *inferred* from word value
1 selecting a separate check for Rice-coded video on an output pipe
(:src:`divo-firmware-2.4 0x8000c424 to 0x8000c4a8`).

The microcode the host loads for a packing is a packer file of 1344 bytes: a
64-byte header that the library reads, and a 1280-byte body that it sends to
the board (:src:`divo-plugin-2.4 0x5ffe60b0 to 0x5ffe62dc`). The header
carries the packing's group, the pixels and the dwords that fill whole
dwords (`Capture buffer`_), and the library keeps it to size rows. The body
goes in a block load with opcode ``0x23`` and, for the DV packing, ``0x27``
(:src:`divo-plugin-2.4 0x5ffe62b8 to 0x5ffe62d0, 0x5ffe5bbc`). The request
the library gives the driver names a length of 320, through ioctl
``0x64767321`` (*software expectation*). The unit is dwords, because the body
is 1280 bytes, which is 320 dwords (*inferred*).
The firmware keeps a default packer of the same size and loads it with the
same length (:src:`divo-firmware-2.4 0x8001ab80, 0x8001ac98`). What the
fields of the body select is *unknown*: it is a table of small fields that
nothing read decodes, so the layouts below come from the guide and not from
it.

Capture buffer
--------------

A capture fills a buffer with the memory node's packing and colour space, not
those of the video side. The video side is 4:2:2:4 serial or 4:4:4:4 dual
serial (guide, chapter 1, page 9). The memory interface takes all four colour
spaces and the video interface only RP 175 and CCIR 601-2, with a transcoder
between them that converts the colour space (guide, chapter 1, page 10).
Both are *established*. Whether the board also converts between the two
sampling patterns is *inferred*. A model that does not convert should present
the video-side data in a YCbCr packing in the CCIR 601 colour space
(*approximation*). The model's 24-bit packing is the exception: it assumes an
RGB memory and converts (`Where the model differs`_).

.. list-table::
   :header-rows: 1
   :widths: 60 14 26

   * - Fact
     - Rating
     - Source
   * - Bytes rise in address by 1. Within a byte the most significant bit
       comes first, and the components of a sample run from most to least
       significant bit in the order each layout below names. A layout is the
       smallest repeating pattern that is a whole number of bytes, and no
       padding or alignment is added between pixels. Pixels run left to
       right, and the first pixel of a line is a left pixel.
     - *established*
     - Guide, appendix C (pages 80, 81 and 106).
   * - The library rounds the width down to a multiple of the packing's
       group, the smallest run of pixels that fills whole dwords, and sends
       the row size as control word 2: the dwords in a group times the width
       over the pixels in a group.
     - *software expectation*
     - :src:`divo-plugin-2.4 0x5ffe8d30`
   * - Rows follow one another with no gap. Row ``n`` starts at ``n`` times
       the row bytes, and the buffer ends after its last row: it is not
       rounded to a page.
     - *inferred*
     - From the size rule below.
   * - A ``0`` bit may be read as zero and an ``x`` bit as anything. A
       ``p`` bit in a left-justified packing copies the top bits of the
       component beside it, and a writer may leave ``0`` and ``p`` bits as
       garbage. The guide states the copy rule for 10-bit components; the
       12- and 13-bit packings use the same letter.
     - *established*, and *inferred* for the same rule in the 12- and 13-bit
       packings
     - Guide, appendix C (pages 81 and 82).
   * - An ``s`` bit is a sign extension. The guide defines it only for
       ``4444_12_in_16_R`` and ``4444_13_in_16_R``, and the layouts below
       extend it to the other right-justified 12- and 13-bit packings by the
       naming rules.
     - *established* for those two, and *inferred* for the rest
     - Guide, appendix C (pages 81 and 82).
   * - The 12- and 13-bit components are signed. For RGB and RP 175 they are
       often negative, for YUV they are negative when the signal is outside
       the nominal range, and for CCIR 601 they are always positive.
     - *established*
     - Guide, appendix C (pages 99 to 104).
   * - A capture model, as the writer of a buffer, fills ``0`` bits with
       zero, ``p`` bits with a copy of the component's top bits and ``s``
       bits with the sign.
     - *approximation*
     - The model's choice, inside what the guide lets a reader assume.

Packings the plug-in offers
~~~~~~~~~~~~~~~~~~~~~~~~~~~

The plug-in has a table of 51 packings, each a value of the library's own and
the name of a packing in the guide's appendix C
(:src:`divo-plugin-2.4 0x5fff4af8`, count at ``0x5fff5228``;
*software expectation*). It looks a value up in a table of 113 entries, so
values above ``0x70`` are refused. Where the
2.4 package has a packer file for the packing, the file's header gives the group
(*software expectation*). Elsewhere the group is the smallest run of pixels that
fills whole dwords, worked out from the bits a pixel in the guide's table C-1
(pages 83 and 84; *inferred*). The two sources agree for every packing that has
both a file and a guide figure, and for all but one of the others; the exception
is below the table.

.. list-table::
   :header-rows: 1
   :widths: 8 24 14 12 14 14 14

   * - Value
     - Packing
     - Plug-in
     - Bits a pixel
     - Group: pixels / dwords
     - Row bytes at 720
     - Rating of the group
   * - ``0x33``
     - ``444_332``
     - accepted
     - 8
     - 4 / 1
     - 720
     - *inferred*
   * - ``0x34``
     - ``R444_332``
     - accepted
     - 8
     - 4 / 1
     - 720
     - *inferred*
   * - ``0x35``
     - ``0444_8``
     - accepted
     - 32
     - 1 / 1
     - 2880
     - *software expectation*
   * - ``0x36``
     - ``R0444_8``
     - accepted
     - 32
     - 1 / 1
     - 2880
     - *software expectation*
   * - ``0x37``
     - ``444_8``
     - accepted
     - 24
     - 4 / 3
     - 2160
     - *software expectation*
   * - ``0x38``
     - ``R444_8``
     - accepted
     - 24
     - 4 / 3
     - 2160
     - *software expectation*
   * - ``0x39``
     - ``4444_8``
     - accepted
     - 32
     - 1 / 1
     - 2880
     - *software expectation*
   * - ``0x3a``
     - ``R4444_8``
     - accepted
     - 32
     - 1 / 1
     - 2880
     - *software expectation*
   * - ``0x3c``
     - ``242_8``
     - accepted
     - 16
     - 2 / 1
     - 1440
     - *inferred*
   * - ``0x3d``
     - ``R242_8``
     - accepted
     - 16
     - 2 / 1
     - 1440
     - *inferred*
   * - ``0x3e``
     - ``4_8``
     - accepted
     - 8
     - 4 / 1
     - 720
     - *inferred*
   * - ``0x3f``
     - ``4_4``
     - accepted
     - unknown
     - unknown
     - unknown
     - *unknown*
   * - ``0x40``
     - ``4444_10_10_10_2``
     - accepted
     - 32
     - 1 / 1
     - 2880
     - *inferred*
   * - ``0x41``
     - ``R4444_10_10_10_2``
     - accepted
     - 32
     - 1 / 1
     - 2880
     - *inferred*
   * - ``0x42``
     - ``2424_10_10_10_2Z``
     - accepted
     - 32
     - 2 / 2
     - 2880
     - *inferred*
   * - ``0x43``
     - ``R2424_10_10_10_2Z``
     - accepted
     - 32
     - 2 / 2
     - 2880
     - *inferred*
   * - ``0x44``
     - ``242_10_in_16_L``
     - accepted
     - 32
     - 2 / 2
     - 2880
     - *inferred*
   * - ``0x45``
     - ``242_10_in_16_R``
     - accepted
     - 32
     - 2 / 2
     - 2880
     - *inferred*
   * - ``0x46``
     - ``4444_10_in_16_L``
     - refused
     - 64
     - unknown
     - unknown
     - *unknown*
   * - ``0x47``
     - ``4444_10_in_16_R``
     - refused
     - 64
     - unknown
     - unknown
     - *unknown*
   * - ``0x4c``
     - ``4444_13_in_16_L``
     - refused
     - 64
     - unknown
     - unknown
     - *unknown*
   * - ``0x4d``
     - ``4444_13_in_16_R``
     - refused
     - 64
     - unknown
     - unknown
     - *unknown*
   * - ``0x4e``
     - ``4444_12_in_16_L``
     - refused
     - 64
     - unknown
     - unknown
     - *unknown*
   * - ``0x4f``
     - ``4444_12_in_16_R``
     - refused
     - 64
     - unknown
     - unknown
     - *unknown*
   * - ``0x50``
     - ``X4444_5551``
     - accepted
     - 16
     - 2 / 1
     - 1440
     - *inferred*
   * - ``0x52``
     - ``4444_12``
     - accepted
     - 48
     - 2 / 3
     - 4320
     - *inferred*
   * - ``0x53``
     - ``444_12``
     - accepted
     - 36
     - 8 / 9
     - 3240
     - *inferred*
   * - ``0x54``
     - ``4444_6``
     - accepted
     - 24
     - 4 / 3
     - 2160
     - *inferred*
   * - ``0x55``
     - ``444_5_6_5``
     - accepted
     - 16
     - 2 / 1
     - 1440
     - *inferred*
   * - ``0x56``
     - ``242_10``
     - accepted
     - 20
     - 8 / 5
     - 1800
     - *inferred*
   * - ``0x57``
     - ``444_10_in_16_L``
     - accepted
     - 48
     - 2 / 3
     - 4320
     - *software expectation*
   * - ``0x58``
     - ``R242_10_in_16_L``
     - accepted
     - 32
     - 2 / 2
     - 2880
     - *inferred*
   * - ``0x59``
     - ``R242_10_in_16_R``
     - accepted
     - 32
     - 2 / 2
     - 2880
     - *inferred*
   * - ``0x5a``
     - ``R242_10``
     - accepted
     - 20
     - 8 / 5
     - 1800
     - *inferred*
   * - ``0x5c``
     - ``DV``
     - accepted
     - not applicable
     - 4 / 1
     - not applicable
     - *software expectation*
   * - ``0x5d``
     - ``SDTI_DV``
     - accepted
     - 16
     - 2 / 1
     - 1440
     - *software expectation*
   * - ``0x5e``
     - ``444_10_in_16_R``
     - accepted
     - 48
     - 2 / 3
     - 4320
     - *inferred*
   * - ``0x5f``
     - ``444_12_in_16_L``
     - accepted
     - 48
     - 2 / 3
     - 4320
     - *software expectation*
   * - ``0x60``
     - ``444_12_in_16_R``
     - accepted
     - 48
     - 2 / 3
     - 4320
     - *software expectation*
   * - ``0x61``
     - ``2424_8``
     - accepted
     - 24
     - 4 / 3
     - 2160
     - *software expectation*
   * - ``0x62``
     - ``R2424_8``
     - accepted
     - 24
     - 4 / 3
     - 2160
     - *software expectation*
   * - ``0x63``
     - ``R242_12_in_16_L``
     - accepted
     - 32
     - 2 / 2
     - 2880
     - *software expectation*
   * - ``0x64``
     - ``R242_12_in_16_R``
     - accepted
     - 32
     - 2 / 2
     - 2880
     - *software expectation*
   * - ``0x65``
     - ``R2424_12_in_16_L``
     - accepted
     - 48
     - 2 / 3
     - 4320
     - *software expectation*
   * - ``0x66``
     - ``R2424_12_in_16_R``
     - accepted
     - 48
     - 2 / 3
     - 4320
     - *software expectation*
   * - ``0x67``
     - ``242_12_in_16_L``
     - accepted
     - 32
     - 2 / 2
     - 2880
     - *software expectation*
   * - ``0x68``
     - ``242_12_in_16_R``
     - accepted
     - 32
     - 2 / 2
     - 2880
     - *software expectation*
   * - ``0x69``
     - ``2424_12_in_16_L``
     - accepted
     - 48
     - 2 / 3
     - 4320
     - *software expectation*
   * - ``0x6a``
     - ``2424_12_in_16_R``
     - accepted
     - 48
     - 2 / 3
     - 4320
     - *software expectation*
   * - ``0x6f``
     - ``444_13_in_16_R``
     - accepted
     - 48
     - 2 / 3
     - 4320
     - *software expectation*
   * - ``0x70``
     - ``444_13_in_16_L``
     - accepted
     - 48
     - 2 / 3
     - 4320
     - *software expectation*

The group of ``444_10_in_16_R`` is the exception. Its packer file says two
pixels in one dword, which cannot hold three 10-bit components, and every other
10-, 12- and 13-bit 4:4:4 packing, and the 48 bits the name implies, say two
pixels in three dwords. The table takes the second, and a model should not
trust the file for this packing (*inferred*). The packer files of the
``2424_12_in_16`` packings give the alpha depth as 11 bits where the other
components have 12, so their layouts, which assume a 12-bit alpha slot, are
*inferred* for that reason as well. The layout of ``4_4`` is
*unknown*: the plug-in accepts it, and neither the guide nor anything read
draws it. Six packings are refused as 64-bit ones, ``0x46``, ``0x47`` and
``0x4c`` to ``0x4f``, and the 11 values between them that have no name are
refused as unsupported (*software expectation*). The guide still draws the
six, as figures C-29 to C-34 (pages 102 to 105; *established*), so this
plug-in offers fewer packings than the guide describes. The plug-in also
takes the old-style packing numbers 1 to 32 for ten values and maps each to a
new-style packing and colour space; it refuses every other value below ``0x33``
(*software expectation*, :src:`divo-plugin-2.4 0x5ffe8080`).

Several packings share a row length. At 720 pixels a row of 1440 bytes is
``242_8``, ``R242_8``, ``X4444_5551``, ``444_5_6_5`` or ``SDTI_DV``, and a
row of 2880 bytes is one of 16 packings, so the row size does not name the
packing (*inferred*). The board is told only the width, the row size and the
packer body (see `Where the model differs`_).

Size of a buffer
~~~~~~~~~~~~~~~~

The plug-in works out one size for the buffer of a path from the memory
node's controls (:src:`divo-plugin-2.4 0x5ffeb500`; *software expectation*).
The lines are those of a field, 243 or 288, or of a frame, 486 or 576. The
compression is none, 1 for Rice, or 4 or 5 for DV and DVCPRO.

.. list-table::
   :header-rows: 1
   :widths: 30 52 18

   * - Case
     - Size in bytes
     - Source
   * - No compression, no raster mode
     - The dwords in a group times the lines times the width over the pixels
       in a group, times 4. The width is divided by the group first, as an
       integer.
     - :src:`divo-plugin-2.4 0x5ffeb754 to 0x5ffeb798`
   * - No compression, raster mode 1
     - 900,900 (``0xdbf24``) for 525-line, 1,080,000 (``0x107ac0``) for
       625-line, chosen by the pipe's timing word.
     - :src:`divo-plugin-2.4 0x5ffeb6d8 to 0x5ffeb7c0`
   * - No compression, any other raster mode
     - Refused with an error and no size.
     - :src:`divo-plugin-2.4 0x5ffeb730`
   * - Rice
     - ``trunc((width * lines * bits * factor + 7) * 1.07 * 0.125)``. On a
       capture pipe ``bits`` is 8, 10, 12 or 13 and ``factor`` is 2, 3, 3 or
       4 as the Rice precision and sampling controls, 0 to 3, select. On a
       playout pipe they are 13 and 4. A capture type of 1 is first treated
       as 4, with the height halved.
     - :src:`divo-plugin-2.4 0x5ffeb5a8 to 0x5ffeb698`
   * - DV or DVCPRO
     - 120,000 (``0x1d4c0``) for 525-line, 144,000 (``0x23280``) for
       625-line.
     - :src:`divo-plugin-2.4 0x5ffeb714 to 0x5ffeb7d4`

All of the rows are *software expectation*. The 1.07 leaves 7 percent headroom
over the bit count, and the 7 rounds up before the scale to bytes (*inferred*).
Which control sets the raster mode was not traced, and the layout of a raster
buffer is *unknown*. The page count in the buffer word is the size over 16384,
rounded up, as for a playout buffer. At 720 pixels, ``2424_8`` has rows of
2160 bytes, which is 524,880 bytes for a 525-line field and 1,049,760 for a
frame. ``R4444_8`` has rows of 2880 bytes, which is 829,440 for a 625-line
field and 1,658,880 for a frame.

Packing layouts
---------------

Each entry is one repeating group: byte 0 is the lowest address, and the next
group follows directly. The first component named in a byte is its most
significant. ``R``, ``G``, ``B`` and ``A`` are the RGBA colour set. For YCbCr the
same positions hold ``V`` (Cr) where ``R`` is drawn, ``Y`` where ``G``, ``U``
(Cb) where ``B``, and ``A`` where ``A`` (guide, appendix C, page 81). A 4:2:2
packing names its two luma samples ``Y0``, the left one, which is co-sited with
the chroma, and ``Y1``, the right one (guide, page 106). In ``[hi:lo]``, 0 is
the least significant bit of the component. ``0`` is a zero bit, ``p`` a copy of
the component's top bits, ``s`` a sign extension and ``x`` an undefined bit.
The layouts the guide draws are *established*. For the 16 it does not, the
naming rules give the layout: ``R`` swaps the two halves of a pair in a 4:2:2
packing and reverses the component order otherwise, ``_L`` keeps pad bits low
and ``_R`` high, and ``2424`` adds an alpha slot to each pixel (guide, pages 83
and 84; the rating of each is *inferred*).

.. list-table::
   :header-rows: 1
   :widths: 24 30 46

   * - Packing
     - Rating and source
     - Bytes of one group, in address order
   * - ``444_332``
     - *established*. Guide, figure C-4 (page 86).
     - | 0: R[2:0] G[2:0] B[1:0]
   * - ``R444_332``
     - *established*. Guide, figure C-3 (page 86).
     - | 0: B[1:0] G[2:0] R[2:0]
   * - ``0444_8``
     - *established*. Guide, figure C-17 (page 94).
     - | 0: x[7:0]
       | 1: R[7:0]
       | 2: G[7:0]
       | 3: B[7:0]
   * - ``R0444_8``
     - *established*. Guide, figure C-16 (page 93).
     - | 0: x[7:0]
       | 1: B[7:0]
       | 2: G[7:0]
       | 3: R[7:0]
   * - ``444_8``
     - *established*. Guide, figure C-11 (page 90).
     - | 0: R[7:0]
       | 1: G[7:0]
       | 2: B[7:0]
   * - ``R444_8``
     - *established*. Guide, figure C-12 (page 90).
     - | 0: B[7:0]
       | 1: G[7:0]
       | 2: R[7:0]
   * - ``4444_8``
     - *established*. Guide, figure C-14 (page 92).
     - | 0: R[7:0]
       | 1: G[7:0]
       | 2: B[7:0]
       | 3: A[7:0]
   * - ``R4444_8``
     - *established*. Guide, figure C-15 (page 93).
     - | 0: A[7:0]
       | 1: B[7:0]
       | 2: G[7:0]
       | 3: R[7:0]
   * - ``242_8``
     - *established*. Guide, figure C-5 (page 87).
     - | 0: V[7:0]
       | 1: Y0[7:0]
       | 2: U[7:0]
       | 3: Y1[7:0]
   * - ``R242_8``
     - *established*. Guide, figure C-6 (page 87).
     - | 0: U[7:0]
       | 1: Y0[7:0]
       | 2: V[7:0]
       | 3: Y1[7:0]
   * - ``4_8``
     - *established*. Guide, figure C-2 (page 85).
     - | 0: Y[7:0]
   * - ``4444_10_10_10_2``
     - *established*. Guide, figure C-18 (page 95).
     - | 0: R[9:2]
       | 1: R[1:0] G[9:4]
       | 2: G[3:0] B[9:6]
       | 3: B[5:0] A[1:0]
   * - ``R4444_10_10_10_2``
     - *established* for the packing's layout; that this board uses it
       unchanged is *inferred*. :src:`007-3968-002 figure C-13, p. 70`.
     - | 0: A[1:0] B[9:4]
       | 1: B[3:0] G[9:6]
       | 2: G[5:0] R[9:8]
       | 3: R[7:0]
   * - ``2424_10_10_10_2Z``
     - *established*. Guide, figure C-19 (page 96).
     - | 0: V[9:2]
       | 1: V[1:0] Y0[9:4]
       | 2: Y0[3:0] A0[9:6]
       | 3: A0[5:0] 0[1:0]
       | 4: U[9:2]
       | 5: U[1:0] Y1[9:4]
       | 6: Y1[3:0] A1[9:6]
       | 7: A1[5:0] 0[1:0]
   * - ``R2424_10_10_10_2Z``
     - *established*. Guide, figure C-20 (page 96).
     - | 0: U[9:2]
       | 1: U[1:0] Y0[9:4]
       | 2: Y0[3:0] A0[9:6]
       | 3: A0[5:0] 0[1:0]
       | 4: V[9:2]
       | 5: V[1:0] Y1[9:4]
       | 6: Y1[3:0] A1[9:6]
       | 7: A1[5:0] 0[1:0]
   * - ``242_10_in_16_L``
     - *established*. Guide, figure C-21 (page 97).
     - | 0: V[9:2]
       | 1: V[1:0] p[5:0]
       | 2: Y0[9:2]
       | 3: Y0[1:0] p[5:0]
       | 4: U[9:2]
       | 5: U[1:0] p[5:0]
       | 6: Y1[9:2]
       | 7: Y1[1:0] p[5:0]
   * - ``242_10_in_16_R``
     - *established*. Guide, figure C-22 (page 97).
     - | 0: 0[5:0] V[9:8]
       | 1: V[7:0]
       | 2: 0[5:0] Y0[9:8]
       | 3: Y0[7:0]
       | 4: 0[5:0] U[9:8]
       | 5: U[7:0]
       | 6: 0[5:0] Y1[9:8]
       | 7: Y1[7:0]
   * - ``X4444_5551``
     - *established*. Guide, figure C-7 (page 88).
     - | 0: A[0] R[4:0] G[4:3]
       | 1: G[2:0] B[4:0]
   * - ``4444_12``
     - *established*. Guide, figure C-27 (page 100).
     - | 0: R[11:4]
       | 1: R[3:0] G[11:8]
       | 2: G[7:0]
       | 3: B[11:4]
       | 4: B[3:0] A[11:8]
       | 5: A[7:0]
   * - ``444_12``
     - *established*. Guide, figure C-26 (page 99).
     - | 0: R0[11:4]
       | 1: R0[3:0] G0[11:8]
       | 2: G0[7:0]
       | 3: B0[11:4]
       | 4: B0[3:0] R1[11:8]
       | 5: R1[7:0]
       | 6: G1[11:4]
       | 7: G1[3:0] B1[11:8]
       | 8: B1[7:0]
   * - ``4444_6``
     - *established*. Guide, figure C-13 (page 91).
     - | 0: R[5:0] G[5:4]
       | 1: G[3:0] B[5:2]
       | 2: B[1:0] A[5:0]
   * - ``444_5_6_5``
     - *established*. Guide, figure C-8 (page 88).
     - | 0: R[4:0] G[5:3]
       | 1: G[2:0] B[4:0]
   * - ``242_10``
     - *established*. Guide, figure C-9 (page 89).
     - | 0: V[9:2]
       | 1: V[1:0] Y0[9:4]
       | 2: Y0[3:0] U[9:6]
       | 3: U[5:0] Y1[9:8]
       | 4: Y1[7:0]
   * - ``444_10_in_16_L``
     - *established*. Guide, figure C-28 (page 101).
     - | 0: R[9:2]
       | 1: R[1:0] p[5:0]
       | 2: G[9:2]
       | 3: G[1:0] p[5:0]
       | 4: B[9:2]
       | 5: B[1:0] p[5:0]
   * - ``R242_10_in_16_L``
     - *established*. Guide, figure C-23 (page 98).
     - | 0: U[9:2]
       | 1: U[1:0] p[5:0]
       | 2: Y0[9:2]
       | 3: Y0[1:0] p[5:0]
       | 4: V[9:2]
       | 5: V[1:0] p[5:0]
       | 6: Y1[9:2]
       | 7: Y1[1:0] p[5:0]
   * - ``R242_10_in_16_R``
     - *established*. Guide, figure C-24 (page 98).
     - | 0: 0[5:0] U[9:8]
       | 1: U[7:0]
       | 2: 0[5:0] Y0[9:8]
       | 3: Y0[7:0]
       | 4: 0[5:0] V[9:8]
       | 5: V[7:0]
       | 6: 0[5:0] Y1[9:8]
       | 7: Y1[7:0]
   * - ``R242_10``
     - *established*. Guide, figure C-10 (page 89).
     - | 0: U[9:2]
       | 1: U[1:0] Y0[9:4]
       | 2: Y0[3:0] V[9:6]
       | 3: V[5:0] Y1[9:8]
       | 4: Y1[7:0]
   * - ``SDTI_DV``
     - *established*. Guide, figure C-25 (page 99).
     - | 0: Cb[7:0]
       | 1: Y0[7:0]
       | 2: Cr[7:0]
       | 3: Y1[7:0]
   * - ``444_10_in_16_R``
     - *inferred* from the naming rules.
     - | 0: 0[5:0] R[9:8]
       | 1: R[7:0]
       | 2: 0[5:0] G[9:8]
       | 3: G[7:0]
       | 4: 0[5:0] B[9:8]
       | 5: B[7:0]
   * - ``444_12_in_16_L``
     - *inferred* from the naming rules.
     - | 0: R[11:4]
       | 1: R[3:0] p[3:0]
       | 2: G[11:4]
       | 3: G[3:0] p[3:0]
       | 4: B[11:4]
       | 5: B[3:0] p[3:0]
   * - ``444_12_in_16_R``
     - *inferred* from the naming rules.
     - | 0: s[3:0] R[11:8]
       | 1: R[7:0]
       | 2: s[3:0] G[11:8]
       | 3: G[7:0]
       | 4: s[3:0] B[11:8]
       | 5: B[7:0]
   * - ``2424_8``
     - *inferred* from the naming rules.
     - | 0: V[7:0]
       | 1: Y0[7:0]
       | 2: A0[7:0]
       | 3: U[7:0]
       | 4: Y1[7:0]
       | 5: A1[7:0]
   * - ``R2424_8``
     - *inferred* from the naming rules.
     - | 0: U[7:0]
       | 1: Y0[7:0]
       | 2: A0[7:0]
       | 3: V[7:0]
       | 4: Y1[7:0]
       | 5: A1[7:0]
   * - ``R242_12_in_16_L``
     - *inferred* from the naming rules.
     - | 0: U[11:4]
       | 1: U[3:0] p[3:0]
       | 2: Y0[11:4]
       | 3: Y0[3:0] p[3:0]
       | 4: V[11:4]
       | 5: V[3:0] p[3:0]
       | 6: Y1[11:4]
       | 7: Y1[3:0] p[3:0]
   * - ``R242_12_in_16_R``
     - *inferred* from the naming rules.
     - | 0: s[3:0] U[11:8]
       | 1: U[7:0]
       | 2: s[3:0] Y0[11:8]
       | 3: Y0[7:0]
       | 4: s[3:0] V[11:8]
       | 5: V[7:0]
       | 6: s[3:0] Y1[11:8]
       | 7: Y1[7:0]
   * - ``R2424_12_in_16_L``
     - *inferred* from the naming rules.
     - | 0: U[11:4]
       | 1: U[3:0] p[3:0]
       | 2: Y0[11:4]
       | 3: Y0[3:0] p[3:0]
       | 4: A0[11:4]
       | 5: A0[3:0] p[3:0]
       | 6: V[11:4]
       | 7: V[3:0] p[3:0]
       | 8: Y1[11:4]
       | 9: Y1[3:0] p[3:0]
       | 10: A1[11:4]
       | 11: A1[3:0] p[3:0]
   * - ``R2424_12_in_16_R``
     - *inferred* from the naming rules.
     - | 0: s[3:0] U[11:8]
       | 1: U[7:0]
       | 2: s[3:0] Y0[11:8]
       | 3: Y0[7:0]
       | 4: s[3:0] A0[11:8]
       | 5: A0[7:0]
       | 6: s[3:0] V[11:8]
       | 7: V[7:0]
       | 8: s[3:0] Y1[11:8]
       | 9: Y1[7:0]
       | 10: s[3:0] A1[11:8]
       | 11: A1[7:0]
   * - ``242_12_in_16_L``
     - *inferred* from the naming rules.
     - | 0: V[11:4]
       | 1: V[3:0] p[3:0]
       | 2: Y0[11:4]
       | 3: Y0[3:0] p[3:0]
       | 4: U[11:4]
       | 5: U[3:0] p[3:0]
       | 6: Y1[11:4]
       | 7: Y1[3:0] p[3:0]
   * - ``242_12_in_16_R``
     - *inferred* from the naming rules.
     - | 0: s[3:0] V[11:8]
       | 1: V[7:0]
       | 2: s[3:0] Y0[11:8]
       | 3: Y0[7:0]
       | 4: s[3:0] U[11:8]
       | 5: U[7:0]
       | 6: s[3:0] Y1[11:8]
       | 7: Y1[7:0]
   * - ``2424_12_in_16_L``
     - *inferred* from the naming rules.
     - | 0: V[11:4]
       | 1: V[3:0] p[3:0]
       | 2: Y0[11:4]
       | 3: Y0[3:0] p[3:0]
       | 4: A0[11:4]
       | 5: A0[3:0] p[3:0]
       | 6: U[11:4]
       | 7: U[3:0] p[3:0]
       | 8: Y1[11:4]
       | 9: Y1[3:0] p[3:0]
       | 10: A1[11:4]
       | 11: A1[3:0] p[3:0]
   * - ``2424_12_in_16_R``
     - *inferred* from the naming rules.
     - | 0: s[3:0] V[11:8]
       | 1: V[7:0]
       | 2: s[3:0] Y0[11:8]
       | 3: Y0[7:0]
       | 4: s[3:0] A0[11:8]
       | 5: A0[7:0]
       | 6: s[3:0] U[11:8]
       | 7: U[7:0]
       | 8: s[3:0] Y1[11:8]
       | 9: Y1[7:0]
       | 10: s[3:0] A1[11:8]
       | 11: A1[7:0]
   * - ``444_13_in_16_R``
     - *inferred* from the naming rules.
     - | 0: s[2:0] R[12:8]
       | 1: R[7:0]
       | 2: s[2:0] G[12:8]
       | 3: G[7:0]
       | 4: s[2:0] B[12:8]
       | 5: B[7:0]
   * - ``444_13_in_16_L``
     - *inferred* from the naming rules.
     - | 0: R[12:5]
       | 1: R[4:0] p[2:0]
       | 2: G[12:5]
       | 3: G[4:0] p[2:0]
       | 4: B[12:5]
       | 5: B[4:0] p[2:0]

The DV packing carries a compressed stream, not pixels, and has no layout
(*inferred*). The ``SDTI_DV`` layout is the same byte order as ``R242_8``.

Fields, rows and lines
----------------------

The capture type, control word 6, decides how fields share a buffer
(*software expectation*).

- With type 4 the firmware programs one transfer for each field, into
  consecutive pages. A buffer is one field's active lines, line 0 first and
  in memory order (:src:`divo-firmware-2.4 0x8000f3d0`).
- With type 1 it programs each field with a row skip equal to the row length,
  so the lines of a field land on every other row of the buffer, which holds
  twice the lines of a field in rows. Rows are numbered from 0. Line ``k`` of the
  field that takes the even rows is row ``2k``, and line ``k`` of the other
  field is row ``2k + 1`` (:src:`divo-firmware-2.4 0x80012540`).

The firmware sends a field to the odd rows when
``((dominance == 0) != (timing == 0)) != ((field count & 1) == 0)`` is true
and to the even rows when it is false. ``dominance`` is control word 7,
``timing`` is 0 for 525-line and 1 for 625-line, and the field count is the
count of the completion packet. It was checked in the page-by-page loop, where
every segment starts on an even row when the result is false and on an odd row
when it is true (:src:`divo-firmware-2.4 0x80012b94, 0x80012ba4`;
*software expectation*). Written out:

.. list-table::
   :header-rows: 1
   :widths: 20 30 25 25

   * - Standard
     - Dominance word
     - Field count even
     - Field count odd
   * - 525-line
     - 0
     - odd rows
     - even rows
   * - 525-line
     - 1
     - even rows
     - odd rows
   * - 625-line
     - 0
     - even rows
     - odd rows
   * - 625-line
     - 1
     - odd rows
     - even rows

In frame mode the firmware takes a new buffer only when the field count is
even, and the second field fills the other rows of the same buffer, so the
first field in time is the one with an even count (*software expectation*).

Naming the fields takes two assumptions (*inferred*). The first is that the low
bit of the field count is the F bit of the video, 0 for Field 1: the firmware
keeps the count equal in parity to a field-bit word that it sets at start from a
value whose source was not traced. The second is that dominance 0 is the
guide's F1-dominant setting, which the plug-in passes through. With both, the
Field 1 rows are the odd rows for 525-line F1-dominant and the even rows for
625-line F1-dominant, and the other two cases swap. That matches the guide's
output convention in all four cases: with F1 dominant the field with the
topmost line is Field 2 in 525-line and Field 1 in 625-line, and with F2
dominant they swap (guide, figure 2-2 and the deinterlace example, pages 33 to
35; *established* for the output convention). That a capture uses the same
convention is *inferred*. Whether the field count's low bit is the F bit as a
hardware fact is *unknown*.

Line windows
~~~~~~~~~~~~

The library writes the capture window to the board as board writes, and the
firmware sets the same defaults (:src:`divo-plugin-2.4 0x5ffe63a0`,
:src:`divo-firmware-2.4 0x8000a030`). The numbers agree except for the
horizontal end. The line numbers are the board's and are not the guide's raster
line numbers. All of the rows are *software expectation* unless said otherwise.

.. list-table::
   :header-rows: 1
   :widths: 40 30 30

   * - Value
     - 525-line
     - 625-line
   * - Horizontal start: 267 or 279, plus 2 for each pixel of x offset
     - 267
     - 279
   * - Horizontal end the library writes: the start plus twice the width
     - 1707
     - 1719
   * - Horizontal end in the firmware's defaults
     - 1706
     - 1718
   * - Window A, lines in the registers at ``0x07e08034`` and ``0x07e08038``
     - 17 to 259
     - 23 to 310
   * - Window B, lines in the registers at ``0x07e08040`` and ``0x07e08044``
     - 17 to 259
     - 22 to 309
   * - Lines in a window, a field
     - 243
     - 288
   * - Lines in a frame
     - 486
     - 576
   * - Guide, Field 1 active lines (*established*)
     - 21 to 263
     - 23 to 310
   * - Guide, Field 2 active lines (*established*)
     - 283 to 525
     - 336 to 623

The guide's active lines are on page 33, and 720 pixels by 486 or 576 lines on
page 26. The library adds its vertical offset to both window starts and ends.
The horizontal window counts bytes of the 4:2:2 stream, two for each pixel, so
720 pixels span 1440 of them. The capture end is the start plus 1440
(267 + 1440 = 1707), one more than the firmware's value, and no immediate of 1707
or 1719 exists in the firmware (:src:`divo-plugin-2.4 0x5ffe6460`). The library's
playout branch starts 2 higher and ends at 1710 and 1722, which are the
firmware's playout values. Whether the end register is inclusive is
*unknown*.

Window A equals the guide's Field 1 lines for 625-line, and window B equals its
Field 2 lines with an offset of 314. For 525-line both windows are 17 to 259,
four lines before the guide's Field 1. So window A is read as Field 1 and
window B as Field 2 for 625-line only (*inferred*), and the board's line origin
for 525-line is *unknown*.

SDTI mode 1 moves window A one line later on 525-line, and mode 2 moves every
window 5 or 6 lines earlier on a capture pipe (*software expectation*). Apart
from the windows, the firmware captures the whole raster when its raster word is
non-zero, 900,900 bytes for 525-line (525 lines of 1716 bytes) or 1,080,000 for
625-line (625 lines of 1728), blanking included (:src:`divo-firmware-2.4
0x8000d73c`; *software expectation*). The firmware sets that word from one of
its control indexes, ``0x17``, whose sender was not traced. The raster's layout
is *unknown*.

The image buffer holds active lines only. A separate block reads VITC from two
candidate lines, which the firmware writes to the window bytes ``0x07e0801c``
and ``0x07e08020``: 11 and 10 for 525-line, 14 and 13 for 625-line, with 14 as
its default line number (:src:`divo-firmware-2.4 0x8000b2c0`). It tries one line,
then the other, against a CRC. Which register feeds which is *unknown*
(*software expectation* for the numbers).

The completion packet
---------------------

Each captured buffer completes with a ring entry of type ``0x8000``,
128 bytes of 32 words (:src:`divo-firmware-2.4 0x80006cbc to
0x80006f5c`). All of it is *software expectation* unless a row says
otherwise.

.. list-table::
   :header-rows: 1
   :widths: 14 56 30

   * - Word
     - Content
     - Rating
   * - 0
     - Type, ``0x8000``.
     - *software expectation*
   * - 1
     - Slot, 0 or 1: the slot of the buffer word that started the
       transfer.
     - *software expectation*
   * - 2, 3
     - Board clock, high word first, latched at the field interrupt from
       window offsets ``0x05000600`` and ``0x05000604``. The unit is
       *unknown*: the library's conversion suggests nanoseconds after the
       host's clock offset, which was not traced.
     - *software expectation* for the source
   * - 4, 5
     - Field count, high word first: it goes up by 2 for a frame transfer
       and by 1 for a field transfer, and its low bit is kept equal to the
       firmware's field-bit word on input and opposite to it on output. The
       packet carries the count as it stood before this transfer's step: the
       firmware reads it, then advances it by 1 (:src:`divo-firmware-2.4
       0x80010d2c, 0x80011008`) and, in two of its states, may add 1 more to
       bring the parity into line with the field-bit word (:src:`divo-firmware-2.4
       0x80011050, 0x8001108c, 0x800110cc, 0x8001110c`). The other completion
       path makes no parity correction (:src:`divo-firmware-2.4 0x80011920`).
     - *software expectation*
   * - 6
     - The number of bytes this transfer wrote: one field's bytes in field
       mode (capture type 4), the whole frame buffer in frame mode (capture
       type 1). It is the size the controls give (`Capture buffer`_), not the
       size of the host's buffer.
     - *software expectation*
   * - 7
     - VITC flag of the first field: 1 if a VITC line passed its CRC (the
       first line is tried, then the second) and bit 2 of window offset
       ``0x05000400`` is clear. What that bit is in hardware is
       *unknown*.
     - *software expectation* for the test
   * - 8
     - VITC flag of the second field: 0 on capture.
     - *software expectation*
   * - 9 to 12
     - First VITC block: hours, minutes, seconds and frames, one decimal
       number in each word. The block is the 28 bytes of words 9 to 15,
       decoded from the raw VITC cells (:src:`divo-firmware-2.4 0x8000e354`).
     - *software expectation*
   * - 13
     - Tag word. Bits 15:8 are the standard tag, 1 for 525-line and 2 for
       625-line. Bits 0, 1 and 2 are one-hot, for 525-line with bit 4 of raw
       cell word 1 set (``0x10101``), 525-line with it clear (``0x102``) and
       625-line (``0x204``), and bit 16 repeats the first case. The same raw
       bit becomes bit 7 of byte ``0x14``. The routine takes its 525-line
       branch when the timing word is 0 (:src:`divo-firmware-2.4 0x8000e464,
       0x8000e474 to 0x8000e498, 0x8000e4f4`).
     - *software expectation* for the values, *inferred* for the names of the
       bits, which come from the shared source bit
   * - 14, 15
     - Rest of the first VITC block, numbered by byte offset in the block
       (words 9 to 15 are bytes 0 to 27). Byte ``0x14``, the first byte of
       word 14, holds three flags: bit 7 drop frame, bit 6 colour frame and bit
       5 the field flag, which it takes from group 3 for 525-line and group 7
       for 625-line. Byte ``0x15`` holds three binary-group flag bits. Bytes
       ``0x16`` to ``0x19`` hold the 32 user bits, two nibbles to a byte with
       the even cell in the low nibble. The rest is unspecified.
     - *software expectation* for the decoding, *inferred* for the flag
       names, which come from the standard's group layout
   * - 16 to 22
     - Second VITC block: in the layout, never filled on capture.
     - *software expectation*
   * - 23, 24
     - SDTI flag (1 when the SDTI mode word is non-zero) and the SDTI
       status word.
     - *software expectation*
   * - 25 to 29
     - Unused.
     - *software expectation*
   * - 30
     - Sequence number: the count of entries the board has sent. The host
       sets the word to ``0xffffffff`` when it initialises the ring, and the
       board's copy overwrites it.
     - *software expectation*
   * - 31
     - Valid, 1. The board's host-interface copy writes words 30 and 31
       after the rest, over whatever the sender put there
       (:src:`divo-firmware-2.4 0x80006dfc to 0x80006e30`).
     - *software expectation*

A transfer completes one buffer: one field in field mode, one frame of two
fields in frame mode. In frame mode the packet is built when the buffer's last
descriptor completes, and which of the two field interrupts raises it was not
retraced, so the timing within the frame is *inferred* (*software expectation*
for the count). The packet carries only the VITC of the field whose end raised
it, and word 8 stays 0 and words 16 to 22 stay unfilled
(*software expectation*).

The driver reads word 6 as the captured byte count. When the block is more
than one page longer, it splits the block and returns the tail to the
pool. It copies words 9 to 15 if word 7 is non-zero, words 16 to 22 if
word 8 is, and word 24 if word 23 is, into the metadata that goes to the
application with the buffer, and it takes the clock and count from words 2
to 5 (*software expectation*). A capture that fails sends type
``0x80000000`` with words 1 to 6 as above and words 7 and 8 zero
(:src:`divo-firmware-2.4 0x8000edc0`).

Status and drops
----------------

Input status arrives only as packets in the same ring, with the type in word
0, and no status register is polled. Each type below is a *software
expectation* from the firmware's code.

.. list-table::
   :header-rows: 1
   :widths: 18 82

   * - Type
     - Meaning and words
   * - ``0x20``
     - Sync lost on a link. Word 1 is the link, 1 for A and 2 for B
       (:src:`divo-firmware-2.4 0x800088e8`).
   * - ``0x01``
     - Sync gained on a link, word 1 as above
       (:src:`divo-firmware-2.4 0x8000897c`).
   * - ``0x02``
     - Input timing changed. Word 1 is the new timing, 0 for 525-line and
       1 for 625-line (:src:`divo-firmware-2.4 0x800092ac to 0x80009560`).
   * - ``0x10000``
     - A field was dropped: sent once for each field time while the stream
       runs with no buffer queued. Words 1 to 4 are the board clock and
       the stream count, high word first.
   * - ``0x100``, ``0x200``
     - Field interrupt for the first or second field, word 0 only
       (:src:`divo-firmware-2.4 0x800089f0, 0x80008d68 to 0x80008d98`).
   * - ``0x80000000``
     - Capture failed, as above.
   * - ``0x80``
     - Firmware error report (:src:`divo-firmware-2.4 0x80005a34`). Word 1
       is the code, among them 18 and 20 for the link A and link B input
       overflows, 19 and 21 for the output underflows, 53 for a firmware
       panic and 55 for a bad timing.

The rule above, one packet for each field time while the stream runs with no
buffer queued, is *inferred*. The exact entry into and exit from the drop state
are *unknown*: the firmware's state routine was read in navigation only.

The board senses the input standard itself. The firmware reads window
offset ``0x07e08054``, takes bit 6 set as "no usable input" and bit 7 as
the standard (1 for 625-line), and on a difference from its current timing
reprograms the receiver and sends the ``0x02`` packet
(:src:`divo-firmware-2.4 0x80008e98`). The bits' meanings are *inferred*
from that use. The host reads bit 3 of window offset ``0x07e08004`` once, at
path creation, as 625-line (:src:`divo-plugin-2.4 0x5ffe3110 to
0x5ffe3138`), and only sets timing after that (*software expectation*).

The firmware answers a register read with type ``0x04000000``: word 1 is
the value and word 2 the return code (:src:`divo-firmware-2.4 0x80003ca8 to
0x80003cb4`). The three read opcodes share one handler (:src:`divo-firmware-2.4
0x8002e114, 0x80003ba0`): ``0x10`` is a byte load, ``0x11`` a halfword load
and ``0x12`` a word load, all from board address bits 25:0
(:src:`divo-firmware-2.4 0x80003be0, 0x80003c44, 0x80003ca0`). A halfword
read with address bit 0 set and a word read with either low bit set return
code 14 (:src:`divo-firmware-2.4 0x80003c1c, 0x80003c78`), and word 1 is
then not written (:src:`divo-firmware-2.4 0x80003c30, 0x80003c8c`). As far as
the firmware's code shows, it sends types ``0x10000`` and ``0x20000`` only as
the field skip or repeat packet, and every send goes through one routine
(:src:`divo-firmware-2.4 0x8000f2d8`); a type built at run time from other
values was not traced (*software expectation*). Which reply type the host's
read path accepts is *unknown*: the driver stores a ``0x04000000`` packet
beside its consumer-index shadow and wakes the waiter, and a ``0x10000`` or
``0x20000`` packet also wakes one.

Still unknown
-------------

Each of these is *unknown*, with what would settle it:

- Which field takes the even rows of an interleaved capture, as a hardware
  fact. The rule is read (`Fields, rows and lines`_); what is open is whether
  the field count's low bit is the video F bit, where the firmware sets its
  field-bit word at start from a value whose source was not traced, and whether
  dominance 0 is the library's F1-dominant setting, whose header is not held.
  One capture of a still frame with a known first field in each dominance would
  settle both.
- What the packer body's fields select. The layouts come from the guide, and
  the body is a table of small fields that nothing read decodes. The pair of
  packer files for ``2424_8`` and ``R2424_8``, which differ only by two swapped
  groups of fields, is the cheapest start for a decode, and one capture of a
  known pattern in one packing would settle one table. The packer files of the
  older packings, whose capture files the 2.4 package does not hold, were not
  read.
- Whether a capture writes the layout the guide draws for each packing, for the
  16 packings it does not draw, and for ``4_4``, ``444_10_in_16_R`` and the six
  refused 64-bit ones. One capture of a known pattern in each would settle it.
- Where the board's line counter starts for 525-line, whether the horizontal end
  register is inclusive, and the layout of a raster capture (`Fields, rows and
  lines`_).
- Whether the host's DMA path swaps the bytes of a capture buffer, as the
  Bridge's window does for playout, and what the colour matrices the library
  writes to ``0x07e00048`` and ``0x07e0004c`` hold.
- What bit 1 of control ``0x13`` and the 88 bytes the driver copies from
  its DMA call's argument do, and the exact drop-state transitions: a full
  read of the library's transfer begin path and of the firmware's state
  and trigger code.
- What the strap and status bits are in hardware: bit 0 of ``0x05000004``,
  bit 7 of ``0x07e08000``, bit 3 of ``0x07e08004``, bits 7 and 6 of
  ``0x07e08054`` and bit 2 of ``0x05000400``. What would settle it is an
  8-bit read of each on each pipe, with no input and with 525-line and
  625-line input. The firmware reads each as a plain byte load, which
  suggests no side effect but does not show one.
- Which reply type the host's read path accepts, ``0x04000000`` or the
  skip packet types: a full read of the driver's synchronous-read wait and
  of the wake-up for each packet type.
- The unit of the board clock in words 2 and 3: the library's conversion
  suggests nanoseconds, and the driver's and library's conversions of it
  were not traced.
- Whether the driver takes the clock-and-count block that the firmware's
  count thread sends on an output pipe as the playout completion.

Where the model differs
-----------------------

Direction belongs to the pipe, as the firmware and the library have it
(`Pipe and direction`_). Each LINC has a pipe number, the ``pipe`` property, 0
or 1 (another value is refused at realize): the board gives LINC 0 pipe 0 and
LINC 1 pipe 1, and a standalone function defaults to 0. A buffer word on pipe
1 is a memory-to-video one and plays to that pipe's sink (`Video out`_). A
buffer word on pipe 0 is a capture: the model fills the buffer by DMA and
completes it with a ``0x8000`` packet, and the buffer is never played. So
``out-sink`` of LINC 0 can never receive a frame, and a LINC 0 made with one
logs that once with ``LOG_UNIMP`` when it is realized. A guest that plays out
on pipe 0, which the shipped library does not, gets a capture. In each of the
differences below, the model's value is an *approximation* unless said
otherwise and the firmware's or library's is a *software expectation*:

- Source. Without an ``in-source`` (`Video in`_) the model has no video
  input, so a capture writes a picture it
  makes up, in a YCbCr packing in the CCIR 601 colour space, as `Capture buffer`_
  says a model that does not convert should, except for the 24-bit packing
  (the RGB capture bullet below). For sample ``x`` of line ``k`` in a field of bit ``F``
  (the low bit of the field count), the 8-bit luma of pixel ``x`` is
  ``16 + (7 x + 3 k + 100 F) mod 220``, its Cb is ``16 + (5 (x / 2) + k + 40 F)
  mod 225`` and its Cr is ``16 + (3 (x / 2) + 2 k + 60 F) mod 225``. They stay
  in the CCIR 601 range, and the picture differs between the fields and the
  lines. A packing with 10-bit components takes the 8-bit value ``v`` as
  ``(v << 2) | (v >> 6)``, the top two bits again at the bottom, and a ``p``
  bit copies the component's top bits, as the table above lets a writer do.
  A ``0`` bit is zero. No packing here has an ``s`` or an ``x`` bit.
  With an ``in-source`` the samples are the file's instead of the ramp's, and
  the same packings, byte order and 24-bit conversion apply.
- Packing of a capture. The board is told only the width, the row size and the
  packer body, and nothing read says what in the body names the packing
  (*unknown*; *inferred* that nothing else carries it). The model takes the
  packing from the row length, which does not name it (`Packings the plug-in
  offers`_). It writes five, each a layout the guide draws: ``4_8`` for 8 bits
  a pixel (luma only), ``R242_8`` for 16, ``444_8`` for 24, ``R242_10`` for 20
  and ``R242_10_in_16_L`` for 32. A row that fits none of them, such as the 64
  bits a pixel, is refused: a packing with an alpha slot has no value to put
  in it, as the model has no link B.
- RGB capture. A row of 24 bits a pixel is written as ``444_8``, bytes R, G, B
  (figure C-11). ``R444_8``, bytes B, G, R, has the same row size, and the
  packing value the host sets in the memory node selects between them while
  the board is never told it, so the choice is an *approximation* (the playout
  of a 24-bit row makes the same one). The buffer holds the colour space of
  the host's memory node (*inferred*, from the colour-space control the
  library sets, which the board never reports), and the board converts from
  the video side's CCIR 601 when they differ, with a matrix the library
  writes (*software expectation*; the plug-in's colour set-up, the page's
  ``0x7dbdc0``). The coefficient format of that matrix is not decoded here, so
  the model does not read it, and it does not know the memory node's colour
  space. It assumes the memory is RGB for 24 bits, as the playout does
  (*approximation*), and converts the picture below to RGB with the inverse of the guide's
  appendix D matrix that the playout uses, rounded and clamped to 0 to 255.
  That fixed matrix is an *approximation* of the board's. The picture is
  made in YCbCr first, and its chroma is far from neutral in the first
  pixels of a line, where R and B clamp at 0.
- Observed on the model. Inferno 6.2.5's Input Clip, started from the
  application's clip page with ``Video DIVO`` and ``Vtr none``, sets on
  pipe 0 a width of 720, a row of 540 dwords (24 bits a pixel), 243 lines in a field and capture
  type 4, and shows the panel line ``YCbCr->RGB CCIR601 525 (8-bit prec.)``.
  Before the ``444_8`` capture the model refused every buffer (2593 refusals
  in one session, one per field time) and the preview stayed black. That is
  the guest's request, seen on this model and not on a board.
- Compression other than none and a non-zero raster word (control ``0x17``)
  are refused too.
- Refused captures. A capture the model cannot write completes with a packet
  of type ``0x80000000`` (the page's failed capture), whose words 1 to 5 are
  filled as for a completion, word 6 is 0 (nothing was written) and words 7
  and 8 are 0 (*approximation*: the page gives the word 6 of a failure as
  "as above"). The buffer is left alone and the reason is logged: a row with
  no packing or a compressed or raster capture with ``LOG_UNIMP``, and a page
  count that differs from the controls', a capture type other than 1 or 4, a
  standard word above 1 or a dominance word above 1 with ``LOG_GUEST_ERROR``.
  The firmware panics on a page count or a capture type it does not take
  (:src:`divo-firmware-2.4 0x8000c3b8, 0x8000cb2c`), and the model has no
  panic report, so it sends the failed packet.
- Field placement. The model acts on the standard (control word 3), the
  dominance (word 7) and the field count by the rule of `Fields, rows and
  lines`_, with the field count's low bit as the F bit, both
  *inferred* there. It does not act on the SDTI mode (word 10) but for the SDTI flag in
  word 23 of the packet; the status word 24 stays 0. It has no line windows:
  the picture is made for the active lines and the VITC lines do not exist.
- Count and rhythm. The count goes up by 2 for a frame and 1 for a field,
  and the packet carries it as it stood before the step, as the firmware's
  does (:src:`divo-firmware-2.4 0x80008c58 to 0x80008c80, 0x80008ccc`). The
  model leaves out the firmware's parity fix-up. In field mode a buffer
  completes each field time, 1001/60000 s for 525-line video and 1/50 s for
  625-line. The library accepts only the full rate, 60 or 50 a second, and
  halves it in frame mode, so a field time is half a frame time. The
  standard is the one the host's control word 3 gives, since the model
  senses no input.
- Time code. The packet's VITC flag, word 7, is always 1 and the block in
  words 9 to 12 is a time code the model makes up: the frames since the
  stream started, at 30 a second for 525-line and 25 for 625-line,
  counted as non-drop, and the tag in word 13 is ``0x102`` or ``0x204`` to
  match (never the drop-frame ``0x10101``). Words 14 and 15 are 0, so the
  flags and user bits are clear, and words 16 to 22 are unfilled. Word 8 is 0.
- Byte order of the buffer. Whether the host's DMA path swaps the bytes of a
  capture buffer is *unknown* (`Still unknown`_). The model writes each dword
  of the buffer reversed, as it puts back the dwords of a playout buffer, so
  the host finds the bytes in the order the guide's figures draw them. The
  Bridge model's reversal on a write is the other half of that.
- Word 30. The model keeps no sequence count: it leaves word 30 of a ring
  entry as the host set it, for a capture packet as for every other, where
  the board's copy overwrites it with the count of entries sent.
- Packets never sent. The model sends no dropped-field packet, no
  sync-lost, sync-gained or timing packet, no field interrupt packet and no
  firmware error report, and no event reaches the host.
- Source reads. A byte read of ``0x05000004`` gives 1 on pipe 0 and 0 on
  pipe 1, and one of ``0x07e08000`` gives ``0x80`` on pipe 0 and 0 on pipe
  1, which is what the library and the firmware need to take the capture
  path on pipe 0 (*inferred*; `Pipe and direction`_). The model takes bits
  25:0 of the word as the address, as the firmware does, so ``0x07e08000``
  and ``0x03e08000`` are one byte. Every other board
  address reads 0, as the model has no source: bit 3 of ``0x07e08004`` and
  bits 7 and 6 of ``0x07e08054`` therefore report a 525-line input with a
  usable signal on both pipes, and no standard change is ever sensed. A
  halfword or word read that covers a strap byte reads 0 and is logged with
  ``LOG_UNIMP``, since the byte lane of the strap in a wider load is not
  known; the library does not make one.
- Playout count. On output the firmware builds no ``0x8000`` packet: the
  count reaches the host in a clock-and-count block that a separate thread
  sends by DMA (:src:`divo-firmware-2.4 0x80007010`), with 1 added to the
  low word when a record word is non-zero on an output pipe
  (:src:`divo-firmware-2.4 0x80007124 to 0x80007130`). Whether the driver
  takes that block as the playout completion is *unknown*, so the model's
  ``0x8000`` packet for a playout buffer is an *approximation*.
- Packer block. The stand-in reads one 128-byte unit of a packer block and
  discards it. The host's block is 1280 bytes and its request names a length of
  320 (`Starting a capture`_). The read is an *approximation*, harmless while the
  body is not used.

Firmware stand-in
=================

This stand-in is an *approximation*. Without it the video daemon's first
read of a board register sends an opcode ``0x10`` read and waits for the
reply packet for ever. The stand-in is the model's whole replacement for the
board's firmware: it executes nothing and keeps no board memory. Every packet
it sends, replies and consumer-index packets alike, goes out 100 microseconds
after the store that caused it, an *approximation*: a real board answers
after its firmware runs, and a packet that arrived inside the store could beat
the host to its wait.

.. list-table::
   :header-rows: 1
   :widths: 22 78

   * - Word
     - Stand-in action
   * - ``0x10``, ``0x11``, ``0x12``
     - Post a packet of type ``0x04000000``, as the firmware does: word 1
       is the value (0, but for the two strap bytes the input pipe reads,
       see `Pipe and direction`_ and the limitation below) and word 2 the
       return code, 14 for a halfword read at an odd address or a word read
       at an address with either low bit set, else 0. Word 1 is 0 for code
       14, where the firmware leaves it unwritten. A halfword read, which no
       caller was seen to send, is also logged with ``LOG_UNIMP``.
   * - ``0x20``
     - Read the count of command words (8 bytes each) from the DMA address
       through the PCI DMA path, run each as a command word of its own (the
       control words matter, see `Mailbox`_), and post type ``0x08000000``
       with the scratch slot in word 2.
   * - ``0x23``, ``0x25``, ``0x27``, ``0x28``
     - Read one 128-byte unit from the DMA address, discard it, and post
       ``0x20000000`` (video packer) or, for ``0x28``, ``0x40000000`` (audio
       packer), with the scratch slot in word 1. The slot is taken from bits
       50:49 as for ``0x20``.
   * - ``0x21``, ``0x24``, ``0x26``
     - The video DMA (see `Video out`_), which is not a stand-in action.

Limitation. The reply value is 0 for every address but the two strap bytes,
not what the board holds, and a board write sent through the mailbox is
dropped, so nothing a guest wrote that way reads back. Which reply types the
host's read path accepts, how the byte count of a packer block is carried, and
which packer a given opcode loads are not established (*unknown*); the model's
choices only have to avoid the slot fault the host raises for a slot of 4 or
more, so the slot is always 0 to 3. No event packet is ever sent. The
frame-time completions of a video-out buffer are not replies; they are in
`Video out`_.

The host's own text says a read blocks until type ``0x10000`` or ``0x20000``
arrives (*software expectation*). The firmware sends ``0x04000000`` instead
(see `Video in`_), and the stand-in does the same. Whether the host's read
path accepts that type is *unknown*: the driver's wait was not read in full,
and a guest that waits for the skip packet types would wait for ever. The
shipped host works with a real board, which answers reads with ``0x04000000``
as far as the firmware's code shows, so the driver is *inferred* to accept it.
A reply of a skip packet type would read as a dropped field to a
capturing guest (*inferred*).

Discriminating test. ``tests/qtest/sgi-divo-test.c`` sends each opcode and
checks the packet that lands in the ring: the type, the words, that the
interrupt rises and drops with the write-1-to-clear, and that an opcode the
stand-in does not know gets only its consumer-index packet. A different reply
type, a missing consumer-index packet or a stalled completion fails it.

Model limits
============

- The DIVO-DVC board and its codec cards, the VIP, the FPGAs and the video
  engine are not modelled, and video in has no signal: a capture writes a
  picture of the model's own, or a host file's frames if an ``in-source``
  is linked (`Where the model differs`_ lists how the
  capture differs from the firmware's). The packers' microcode is accepted
  and not run.
- A capture writes five packings, takes the packing from the row length and
  refuses compression, raster capture and alpha packings; its RGB packing is
  ``444_8`` only. It sends no dropped-field, sync or timing packet.
- A video-out transfer plays 16, 24 and 32-bit frames (see `Video out`_)
  of the width in control word 0, at the model's frame rates, and no event, retrace or sync packet
  is sent: a guest that asks for one waits.
- Mailbox board writes are dropped and mailbox board reads return 0, but
  for the two strap bytes of pipe 0.
- Whether the host's read path accepts the ``0x04000000`` type the
  stand-in answers reads with is *unknown*; a guest that waits for the
  skip packet types would wait for ever (see `Firmware stand-in`_).
- The flash starts erased on every run and completes every program and
  erase at once.
- The two LINC functions are separate devices; the board has no state of
  its own beyond the Bridge's.
- Whether a real board's PCI window answers the Bridge's byte and halfword
  swap as the model's does, the exact flash part, the PCI class code, the
  Bridge revision, the ring's initial index and the byte order of the
  pixels on the board are not known.
- The Bridge model translates a 32-bit direct-window address into the
  hub's low 2 GiB. The pages the host reached that way sit at the hub
  address that has the same value, so the model reads them there, not
  through the window. That is the model's choice, taken from where a guest
  run found the picture; the Bridge's direct window for a page above 2 GiB
  is not settled here.

Tests
=====

``tests/qtest/sgi-divo-board-test.c`` fits the board on an Onyx2 and checks
the part, revision and device of each function for both products and the
refusal of an unknown one. It does not read the ID PROM bytes through the
Bridge: the part and revision reach the Bridge as properties and the
record layout is the Bridge's. ``tests/qtest/sgi-divo-test.c`` runs one
function behind the Bridge on the libqos head and checks its identity, the
BAR size and that dword ``0x14`` is not a BAR, the window storage and the
special words (the identification word, bit 6 of the control word, the
status register), the interrupt with write-1-to-clear, the mailbox with the
consumer index in the status block, the flash command sequences, the
stand-in's replies and completions into the ring (each read width with its
alignment code, and the two strap bytes on each pipe), the capture type a
pipe resets to, and the video-out stream:
a frame in the sink byte for byte (even pages by a 64-bit address, odd ones
by a 32-bit one), the completions a frame time apart in order with the clock
and frame counter with its step for a frame and for a field, the 625-line
rate, a buffer that is not a frame, the
abort and the stop. The capture on pipe 0 has its own tests: a frame in
525-line and 625-line video with each dominance word, and one field to a
buffer, each against the rows the placement rule gives; each of the five
packings, with its leading bytes worked by hand from the guide's figure and
the whole buffer against a separate bit packer (the RGB one against the
inverse of the forward matrix, to one level), and the tail of the last page
left alone; the completion's words, the interrupt, and no completion before a
field or frame time; the failure packet and its log line for each refusal (a
row with no packing, compression, a raster word, a page count, a capture
type, a standard and a dominance word that the page does not define); the
abort and the stop; a migration of a completion held for its reply delay; and
with a linked source, frames from a Y4M fixture byte for byte (two frames, the
third, the failure when the file ends and the restart at its first frame), a
field capture taking the rows its count gives from one frame, a migration
between the two fields of a pair, the 24-bit conversion of the fixture's
colour, and the failure for a raster that does not match, with its log line.
The picture, the time code and the byte order in these tests are the model's
approximations (`Where the model differs`_), so they pin the model and are
not evidence of the board. The input pipe's tests run the same device with
``pipe=0``, the others with ``pipe=1``. The board test also checks that each
output's sink reaches its LINC, that the sink of pipe 0 is logged once as
unreachable, that the source reaches pipe 0's LINC, the pipe number each LINC
gets and that a pipe other than 0 or 1 is refused.
