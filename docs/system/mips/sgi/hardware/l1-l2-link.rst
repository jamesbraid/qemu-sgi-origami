.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-l1-l2-link-page:

=========================================
L1 to L2 link: rack controller attachment
=========================================

Used in :ref:`sgi-ip35` (Origin 300 and Fuel), :ref:`sgi-ip53` (Origin
350, Onyx 350, Tezro and the Onyx4 host), the Origin 300 PCI expansion
module (:doc:`pci-expansion`) and :term:`NUMAlink` module
(:ref:`sgi-bricks-numalink-module`), and the Origin 3000 and Onyx 3000
C-, I-, N-, V-, R- and CX-bricks (:ref:`sgi-bricks`), which the
``origin3000`` machine's topologies build.

.. seealso::

   Platform pages: :ref:`sgi-ip35`, :ref:`sgi-ip53`.

.. seealso::

   - :doc:`The L1 page <l1>`: the controller's identity, UART, framing
     and packets (:ref:`sgi-l1-framing`) and routing (:ref:`sgi-l1-routing`),
     which this link builds on.
   - :doc:`l1-brick-profiles`: the Origin 3000 brick controllers that carry
     the link.

This page is the L1's link to an L2, the rack controller that reaches every
brick's L1 over USB: the chardev that stands in for the USB bulk pair, the
router segments that carry requests toward the L2, the programs the L2
runs, the configuration request and the table exchange between L1s. The
L1's identity, framing and routing are on :doc:`the L1 page <l1>`.

.. _sgi-l1-l2-link:

L2 link
=======

An L2 is the rack controller that reaches every brick's L1 over USB (:re:`chips devices/l2/README.md#what-it-is @54384fb55f09; established; spec page`). The
model has none. The optional ``l2`` property is a chardev that stands for
the USB bulk pair toward whatever plays the L2: the project's own
stand-in for a test or a companion process, not a hardware wire. With
the property unset, or while no peer is connected, nothing changes: a
request for controller type 1 or 2 gets the router error reply with
detail 8 (:re:`chips devices/l2/README.md#what-a-host-sees-of-it @54384fb55f09; software expectation; software`), and request ``0x000b`` answers the stored setting. The
read-only ``l2-link-up`` property says whether a peer is connected.

``l2-partition-flag`` (0 to 3, default 0) is the initial value of the
two-bit setting that request ``0x000b`` returns and ``0x1008`` writes (:re:`sysco software/firmware/l1/request-code-names.md#general-request-codes @7ffdccfcb15f; software expectation; software`).
The stock :term:`PROM` fetches a partition record from an L2 only after a
nonzero answer, so a test starts that fetch by setting it. It is not the
partition ID that ``0x0009`` returns. What the setting means on a real
controller is *unknown*.

Machine options
---------------

A machine reaches a controller's L1 with three list options, each entry
``<index>=<value>`` where *index* is the zero-based position of the
controller in the selected topology, the same numbering as
``controller-chardev`` (:ref:`sgi-pci-expansion-controller-inputs`):

``controller-l2-chardev.N=<index>=<chardev-id>``
  Sets the ``l2`` property of that controller's L1 to an existing
  chardev. Each chardev serves one controller; a second entry for the
  same controller or the same chardev id, a chardev that does not
  exist, or one that ``controller-chardev`` already uses is refused.
  The catalogue lists each C-brick L1's link as a serial line of kind
  ``l2-link`` (the other bricks' L1s take the same option but have no
  line). A launcher with no L2 peer to attach leaves the line's chardev
  unbacked, may report that and does not refuse the launch; the
  machine runs and the L1 answers as with the property unset. A consumer
  that does not know the kind ignores the line. Router machines always
  list the links. A line names the ``l2-controller`` setting
  (:ref:`sgi-settings`), whose target is the lines rather than a
  property, and a launch binds only the lines whose setting is on. The
  Origin 3200 and Onyx 3200 (the ``origin3200`` and ``onyx3000``
  topologies) name it, off by default. So do the Origin 3400, its
  two-partition form and the Onyx 3400 with InfiniteReality (the
  ``origin3400``, ``origin3400-two-partitions`` and ``onyx3400-ir``
  topologies), on by default. So do the two-router Origin 3400 and the
  32-processor Origin 3800 (``origin3400-two-routers`` and
  ``origin3800``). The other Origin 3800 topologies
  (``origin3800-high-bandwidth`` and the multi-rack topologies from
  ``origin3800-64p`` up to ``origin3800-512p``) name it too, off by
  default; ``--set l2-controller=on`` is accepted on them and untested.
  The owner's guides split the cases by rack height: the L2 is
  included with every tall rack that holds C-bricks, optional in a short
  rack, and required with an R-brick (:src:`007-4311-002 p. 42`,
  :src:`007-4240-002 p. 6, 15, 75, 82-83`, :src:`007-4264-002 p. 24, 26,
  96`, :src:`007-4653-001 p. 116` for the Origin 3900), *established*.
  The catalogue takes a rack with no routers to be a short rack, which
  holds for every current offering. An Origin 3400 holds an L2 as
  standard (:src:`007-4311-002 p. 42`, *established*), as does every rack
  with an R-brick, but whether a launch starts one is a launch choice, so
  its default is an *approximation*. The L2 is the shipped firmware
  running under user-mode emulation behind a model L1 that serves the
  L2's configuration and text-command requests and drops its others
  (:ref:`sgi-l1-l2-command`). The default is on for the five topologies
  above because the PROM booted with the L2 attached on the Origin 3200,
  the Origin 3400, the two-partition Origin 3400, the two-router Origin
  3400, the 32-processor Origin 3800 and the Onyx 3400, and IRIX on the
  Origin 3200, the Origin 3400, the two-router Origin 3400 and the
  32-processor Origin 3800 only. The others reached the PROM menu and no
  further. Apart from timing, NIC ids and the interleaving of one
  boot line, the console output matched a run without the L2. The larger
  Origin 3800 topologies have never been booted with it, so they start
  without it. This list is written by hand: change it with the
  ``l2_controller`` record in the model files.

``controller-l2-partition-flag.N=<index>=<0 to 3>``
  Sets ``l2-partition-flag`` on that controller's L1. It needs no
  chardev, and a value outside 0 to 3 is refused.

``controller-pbay-chardev.N=<index>=<chardev-id>``
  Sets the ``pbay`` property of that controller's L1 to an existing
  chardev, joining it to a power bay (:ref:`sgi-l1-pbay`; the bay end is
  the ``sgi-pbay`` device). The same rules as the L2 link apply, and a
  chardev that ``controller-chardev`` or ``controller-l2-chardev`` uses is
  refused too. The L1 refuses to start on a brick type that does not run the
  power-bay task. The option sets no timing: the ``pbay-tick-us`` and
  ``pbay-poll-ms`` properties are reached with ``-global sgi-l1.<property>``.

All accept an expansion controller and a controller that no module owns
and exactly one compute node names, which is a C-brick's L1 in the
Origin 3000 topologies. A module-owned L1 serves several boards, so an
entry for one, or for an index beyond the topology, is refused. For
example, the two-partition Origin 3400 gives its first partition a link
and a nonzero setting with::

   -chardev socket,id=l2a,path=l2.sock \
   -M origin3000,topology=origin3400-two-partitions,controller-l2-chardev.0=0=l2a,controller-l2-partition-flag.0=0=1

Setting ``controller-l2-chardev`` blocks migration for the reason given
under Limits; ``controller-pbay-chardev`` blocks it because the bay's state
lies outside the machine.

Link format
-----------

The real link carries one router segment per USB transfer. A stream
socket has no transfer boundary, so each message on the chardev is a
one-byte kind followed by its body. Kind 1 is a segment, and its first
two bytes (big endian, counting themselves, at least 6 and at most
1,024) delimit it. Other kinds are reserved: the L1 logs one with
``LOG_GUEST_ERROR`` and skips the byte. The format is the project's own
(``include/hw/misc/sgi-l1-l2-link.h``); the segment inside it is the
field map of the controller's management USB stream, *software expectation* for
the L1 side (:re:`sysco software/firmware/l2/router-packet.md#segment-record @7ffdccfcb15f; software expectation; software`) and *inferred* for what the L2 expects:

.. list-table::
   :header-rows: 1
   :widths: 12 12 76

   * - Offset
     - Width
     - Field
   * - 0
     - 2
     - Segment length, including itself.
   * - 2
     - 1
     - Format byte, 2 as the L1 builds it.
   * - 3
     - 1
     - Flag byte, meaning *unknown*; the model sends 0.
   * - 4
     - 1
     - Low byte of the sequence number.
   * - 5
     - 1
     - Bit 7 set on the first segment of a packet; bits 6:0 the segments
       left, counting this one on the first. A packet is up to 127
       segments, each carrying one less than the last.
   * - 6
     - 1
     - Class: request 0, response 1, event 2.
   * - 7
     - 1
     - Source port, meaning *unknown*; the model sends 0.
   * - 8
     - 4
     - Destination router address.
   * - 12
     - 4
     - Source router address.
   * - 16
     - 1
     - Descriptor count.
   * - 17
     - 1
     - High byte of the sequence number.
   * - 18
     - 2
     - Request or response code.
   * - 20
     - 8 each
     - Descriptors. A scalar is ``00 00 0000`` and a 32-bit value.

Every segment that crosses the link in either direction is the trace
event ``sgi_l1_l2_segment`` with its bytes, so a run's traffic can be
read from the trace.

.. _sgi-l1-l2-user-space:

Running the L2's own programs
-----------------------------

The L2's own programs, taken from the shipped controller image, run under
the PowerPC Linux user-mode emulator (``qemu-ppc``, built with the
``ppc-linux-user`` target) against the unpacked image as ``-L`` root with
``-r 2.4.7``. Two pieces of this tree replace what their kernel gave
them. Neither changes the emulator itself.

``qemu-sgi-l2-hub`` is the host end of the L1 device nodes. It stands for the
L2's USB host controller and hubs, owns the links to the L1 models and
logs everything that crosses them with a timestamp::

   qemu-sgi-l2-hub --dir DIR [--log FILE]

It listens on ``DIR/l1.sock`` (a stream socket) for L1 models and on
``DIR/dev.sock`` (sequenced packets) for the plugin. An L1 connects with
its ``l2`` chardev as a client, for example ``-chardev
socket,id=l2a,path=DIR/l1.sock,reconnect-ms=1000``. Each link gets the lowest
free slot from 0 to 39, which is a USB attach, and a close is a detach. A
slot's 9-byte device record is synthetic (bus 1, two hub ports, device
address slot + 2, ports 1 and slot + 1): its layout is a *software expectation*, the
values the real L2 would show are *unknown* until a rack topology supplies
them. A segment that reaches the hub before the program has opened the
slot's node is queued, up to 256 segments, and delivered in order on open.
Links and nodes are served independently: a program that stops reading a
node, or an L1 that stops reading its link, delays only that slot, and
traffic from several L1s interleaves freely, as in the two-partition
Origin 3400 with both C-brick L1s linked.
A segment the program writes goes to the L1 with the length field set to
the transfer's length, as the kernel driver does. Closing a node resets the
device, which the hub logs; the link has no message for a reset, so the L1
does not see it. The messages between the hub and the plugin are in
``include/hw/misc/sgi-l2-hub.h``.

``sgi-l2-shim`` (``contrib/plugins``) is a TCG plugin for ``qemu-ppc``. With
``hub=DIR`` it serves the programs' system calls on the L1 nodes:

- ``open`` of ``/dev/sgil1_cs`` and ``/dev/sgil1_N`` returns a socket
  connected to the hub, so ``read``, ``write`` and ``poll`` run on the host
  with one message per transfer. A slot with no L1 is ``ENODEV`` and one
  already open is ``EBUSY``.
- The driver's ioctls are answered: revision 2 (``0x40045306``), the device
  record by slot or by node (``0xc0095307``, ``0x40095304``), and the four
  resets (``0x20005301`` to ``0x20005303``, ``0x20005305``), which the hub
  logs (:re:`sysco software/firmware/l2/userspace.md#4-ioctls @7ffdccfcb15f; software expectation; software`). Any other ioctl on a node is ``ENOTTY``.
- ``/dev/mem`` is a regular file in the root. The programs map the flash
  at physical ``0xfe000000`` (``0xfc000000`` first; :re:`sysco software/firmware/l2/userspace.md#3-device-nodes-and-what-each-program-does-on-each @7ffdccfcb15f; software expectation; software`). The emulator cannot pass
  those offsets to the host, because 32-bit PowerPC hands it the offset
  as a signed number, so the plugin has the guest repeat the call with an
  offset into the file. The file holds 36 MiB: the first 4 MiB stand for
  the empty bus at ``0xfc000000`` and the flash is the 4 MiB at file offset
  ``0x2000000``. A fresh flash is all ones. The daemon reads the flashed
  version from the window, and only the controller image's payload (the
  file without its 0x2c-byte file header) placed at window offset 0 passes
  its header check; the sizes and checksums are a *software expectation*, that the
  flash holds the payload there is *inferred*. The plugin does not fill the
  flash: whoever prepares the file writes the payload.
- Stores into the flash window are decoded after they happen and the plugin
  corrects guest memory: auto-select presents manufacturer ``0x00010001``
  and device ``0x22282228`` at offsets 0 and 4 (:re:`sysco software/firmware/l2/libdrivers.md#address-read-and-id-routines @7ffdccfcb15f; software expectation; software`) until a reset command,
  program clears bits only, sector erase fills the sector with ones
  (31 sectors of 128 KiB, then 8 of 16 KiB; :re:`sysco software/firmware/l2/libdrivers.md#erase @7ffdccfcb15f; software expectation; software`) and chip erase fills the
  window, and the command cycles leave nothing behind. All operations
  complete at once. The command addresses, the doubled halfwords and the
  sector map are *inferred*; the plugin does
  not model the toggle bits the real chip shows during an operation.

Without ``hub`` the plugin only logs the opens and ioctls on ``/dev``
descriptors, which is how the system calls a program needs are collected.
``log=FILE`` redirects the log, ``flash-log=on`` logs each store into the
window and ``trace=on`` logs every ``/dev`` open and the ioctl results.

Limits. A sequenced-packet socket does not behave exactly as the driver
does: a read into a short buffer truncates instead of failing, an empty
non-blocking read is ``EAGAIN``, and a second write does not wait for the
first. The programs read with a buffer larger than any segment and only
when ``poll`` reports data, so none of these paths is expected to run.
Each program that maps the flash keeps its own copy of the window for
restoring command words and for the program step, so two programs that
program the same words see each other's results in the shared file but
not in that copy. The plugin instruments every store, which slows the
programs: a loop of 200 million stores took 2.2 times as long with the
plugin loaded (0.65 s to 1.44 s on the development host). The USB-level
rules of the real link (descriptors, endpoint halts, zero-length packets)
are not exercised.

Requests toward the L2
----------------------

A plain request from the node for type 1 or 2 is forwarded as one
request segment when every argument is an integer, or when it is one
text, which is how the kernel's power-off line ``p <n> pwr d`` leaves
(task 3, code 0). The text goes as the integer code then the string, the
two descriptors the L2's command handler reads (*software expectation*,
routed shutdown sheet; :re:`sysco software/firmware/l2/routed-shutdown-and-partition-fetch.md#answer-in-short @7ffdccfcb15f; software expectation; software`). No other descriptor form is known, so a request
with another argument type keeps the router error reply. The stock PROM
sends its partition-record fetch another way, as the multi-frame
transport (below; :re:`sysco software/firmware/l1/packet-chunks-and-l2-attach.md#1-chunked-requests-from-frames-to-a-router-packet @7ffdccfcb15f; software expectation; software`) carrying a complete inner message for controller type 1, task ``0xa``; the inner
message already has the segment layout, so the model forwards it as it
arrived. In a boot run of the stock firmware it was a 28-byte request
segment with code 1 and one integer argument, 4 on the C-brick in bay 4,
which the firmware sent after asking ``0x000b`` and followed with
``0x1006`` once the reply came. What the argument means is *inferred*:
an L2's partition service reads it as a brick identifier (:re:`sysco software/firmware/l2/routed-shutdown-and-partition-fetch.md#5-the-partition-id-fetch-task-10-code-1 @7ffdccfcb15f; inferred; software`).
While a peer is connected every profile accepts that transport for a
request whose inner destination is controller type 1 or 2. On a profile
without an IRouter of its own, any other chunk frame is handled as it is
with no peer. A packet of more than one fragment is not forwarded.

In both forms the source word is rewritten to the controller's own
rack and bay key in bits 31:12, the requester's UART index and
subchannel in bits 11:5 and task 21 in bits 4:0, the packing the
multi-frame transport uses for its replies. That the controller's key
fills the rest is an *approximation*; the real base is *unknown*.
The peer addresses its response to that word, which is how the model finds
the requester.

Responses from the L2
---------------------

A response segment whose destination names a requester with a request
pending is returned to it.

- To a plain request, the first descriptor is the reply code and every
  further integer descriptor is one integer field of the ordinary reply.
  A response of more than one segment, or with a descriptor that is not
  a scalar, is logged with ``LOG_UNIMP`` and the requester gets the
  router error reply.
- To a chunk-transport request, each segment returns as frames of at most
  113 payload bytes, the way the L1's own writer frames a chain of buffers
  (*software expectation*; :re:`sysco software/firmware/l1/chunked-request-frames.md#chunked-replies-against-the-stock-ip35-proms-reader @ee043a3f60b5; software expectation; software`).
  The first frame of the reply is ``0x3001``. Its count byte is the number
  of segments in the reply and its length field is the whole first
  segment's length, not the frame's payload. Every other frame of a segment
  is ``0x3003`` with count and length zero. Each further segment starts
  with ``0x3002``, a zero count and its own length. No frame closes a
  segment: a ``0x3002`` only ever starts the next one. A segment that fits
  one frame is a single ``0x3001``, or ``0x3002`` for a later segment.

  The stock IP35 PROM's reader takes the length field as the length of the
  buffer the frame starts, counts buffers down from the ``0x3001`` count
  byte, and refuses a ``0x3001`` or ``0x3002`` that arrives before the
  previous buffer is full (frame underflow) and a payload past the length
  (frame overflow). Run against this framing in a model run (stock PROM
  6.210, the setup below), it accepted a 300-byte segment, a reply of two
  150-byte segments and one of 113, 28 and 300 bytes, with no router error,
  and used the partition number served in the first segment, *observed*.
  That shows later segments are consumed, not that their data is used.

  The model sent an earlier form of this to the stock boot firmware (a
  stand-in peer, the two-partition Origin 3400, a nonzero
  ``l2-partition-flag`` on the first C-brick): the length field held each
  frame's own payload length and the last frame of a segment was
  ``0x3002``. A 36-byte segment in one ``0x3001`` frame was accepted and
  its integer used. A 300-byte segment was refused when the length field
  held the whole 300, and accepted when it held the first frame's 113
  bytes. The reader above would give both outcomes (*inferred*): the closing ``0x3002`` arrived
  while 74 bytes were still expected, and the own-length form made the
  first buffer complete after one frame, so the reader stopped there and
  never read the rest. That acceptance therefore says only that the first
  113 bytes carried what the firmware used. Its two-segment replies,
  accepted with either one or two ``0x3001`` frames, do not follow from the
  reader and are not relied on. The
  firmware's wait of about four seconds for a reply is *inferred*: with no
  reply it reported that the wait had failed and went on with the partition
  ID its controller holds.

Segments that are not responses (requests and events from the L2),
responses that name no requester or one with nothing pending, and
continuations out of order are logged and dropped, except the two
requests described next. The L2's other housekeeping requests are not
served, because nothing published says what the L1 answers.

.. _sgi-l1-l2-command:

The L2's text command
---------------------

The L2 turns a console line addressed to a partition, such as ``p 0 pwr
d``, into one text packet per brick: class request, code 0, destination
the brick's rack and slot in bits 27:12 and task 3, two descriptors, the
integer 0 and the string ``power down`` (*software expectation*, routed
shutdown sheet, :re:`sysco software/firmware/l2/routed-shutdown-and-partition-fetch.md#answer-in-short @7ffdccfcb15f; software expectation; software`; the IRIX kernel sends the line when it halts for a power
off). With the link up, the model runs a single-segment request of this
shape for a destination that names this controller (a Cx-brick answers
for each fitted board's slot) through the same interpreter as the
operator's console, so ``power down`` takes the brick off, with the
machine shutdown that the console's ``power down`` brings. A request for
another brick, with other than two descriptors or with a first descriptor
that is not an integer, is logged and dropped. The model runs any line,
not only ``power down``, because the interpreter does not depend on where a
line came from (*inferred* from the host's task 3 running the same
lines); that the L2 sends other lines is *unknown*.

What a real L1 answers is not read. The model answers one segment of
class response to the request's source word from the request's
destination, status 0 and the request's sequence bytes: descriptor 0 is the
line's result (0 or -1), and a string descriptor holds whatever text the
line printed, if any. That is an *approximation*. The L2 waits up to 15
seconds for the answer and prints ``no response`` without it (*software
expectation*, same sheet, :re:`sysco software/firmware/l2/routed-shutdown-and-partition-fetch.md#answer-in-short @7ffdccfcb15f; software expectation; software`), so a request that is not answered shows at the
L2 as a brick that did not reply.

A router's L1 takes no L2 link in the machine builder, so the L2's
``power down`` to a router, which it sends only when every other brick is
off, is not delivered; whether the L2 powers routers down by another path
is *unknown*.

.. _sgi-l1-l2-config:

The L2's configuration request
------------------------------

The L2 daemon sends each attached L1 a recurring request to destination
``0x0ffff00e``: class request, code 0, three descriptors, the integer 6,
the L2's serial setting as a string (or the integer 0 when it has none)
and an integer (*software expectation* for the shipped 1.44.0 daemon; :re:`sysco software/firmware/l2/config-request-reply.md#3-what-a-real-l1-package-1-answers @7ffdccfcb15f; software expectation; software`). Attaching
gives the L2 no route to an L1. The L1 becomes routable at the L2 only
when it answers this request, because the daemon registers it from the
reply (:re:`sysco software/firmware/l2/config-request-reply.md#1-what-the-attach-creates-and-what-the-reply-adds @7ffdccfcb15f; software expectation; software`). With the link up, the model answers a request with exactly these
three descriptors, the first the integer 6 and the third an integer.
Anything else is logged with ``LOG_UNIMP`` and not answered, except a
six-descriptor selector 2 or 13 request (:ref:`sgi-l1-table-exchange`). A controller
whose rack or bay is unset does not answer either, because nothing says
what a real one reports. A request cut short of its three descriptors is
not answered. A string descriptor whose offset or length lies outside the
segment, or whose text is not terminated inside it, is read as no serial
text and the reply goes out without one; what a real L1 does with such a
request is *unknown*, so each is an *approximation*.

Before it builds the reply, on every selector 6 request that is answered, the
controller starts the L1-to-peer-L1 table exchange of selectors 2 and 13
(next section; :re:`sysco software/firmware/l2/config-request-reply.md#3-what-a-real-l1-package-1-answers @7ffdccfcb15f; software expectation; software`). Neither selector is a request to the L2 and neither crosses
the L2 link.

The reply is one segment: class response, destination the request's
source word, status byte 0, the request's code, and these descriptors
(*software expectation*; :re:`sysco software/firmware/l2/config-request-reply.md#3-what-a-real-l1-package-1-answers @7ffdccfcb15f; software expectation; software`): the integer 7; the request's third
descriptor, echoed; the record count ``N``; the record size 0x70; a bytes
descriptor holding ``N`` index bytes, each a record's position; a bytes
descriptor holding ``N`` records of 0x70 bytes. A nonzero third request
descriptor makes the reply the single integer 7 (*software expectation*). The reply
carries the request's two sequence bytes unchanged; that a real L1 copies
them is *inferred*, and what it puts there otherwise is *unknown*, so the
copy is an *approximation*.

The source word is ``(identity << 12) | 0x0e`` with the identity the rack
in bits 15:6 and the bay in bits 5:0; that these are the controller's own
settings is *inferred*. The records come from the controller's module table
of ten entries of 0x70 bytes (:re:`sysco software/firmware/l1/module-table-capacity.md#1-where-the-table-is-and-how-large @7ffdccfcb15f; software expectation; software`): its own entries at 0 to 4 and the entries
learned from the peer on serial port 1 at 5 to 9 (*software expectation* for
the size and the stores; the naming is *inferred*). The reply walks those ten
positions and no more (:re:`sysco software/firmware/l1/module-table-capacity.md#answer-in-short @7ffdccfcb15f; software expectation; software`). A group that arrives on serial port 2 is stored by
the firmware at position 10, which starts at the end of the table: the
firmware writes past it, to an effect that is *unknown* and has no contract
a host could observe. The model keeps nothing for port 2 and lists nothing
above position 9, an *approximation*. The peer-link initialiser opens port
1 and port 9 on types ``C``, ``0``, ``4``, ``7``, ``8`` and ``Q``, port 1 and
ports 9 to 12 on type ``6`` (the Cx-brick), and ports 1 and 2 on ``%``,
``5``, ``O`` and ``!``; so the C-brick and the Cx-brick never write position
10 (*software expectation*, :re:`sysco software/firmware/l1/module-table-capacity.md#which-brick-types-open-port-2 @7ffdccfcb15f; software expectation; software`, with the step that a port that is not opened
receives no frame *inferred*). The model has none of the types that open port
2, so the port 2 store is unreachable by construction, and so is the cut
at eight records. An entry is listed when its word at +0x60 is nonzero
(*software expectation*). A peer group is left out when the name of its first
entry, at +0x40, equals the name of any record already listed, its own
group's included; the head and the four after it are skipped, so with ten
positions only position 5 can start such a group (*software expectation*;
that the L2 is the consumer of the entries learned from a peer is
*inferred*). The index array holds each
listed entry's table index. A record has a nonzero word at +0x00, the rack
in the word at +0x08 and the bay in the word at +0x0c, big endian
(*software expectation* as the fields the L2 routes by); the word at +0x60 is 1, an
*approximation* since its meaning is *unknown*. Every other field is zero
except two the model chooses: the text at +0x40, which holds the brick's
module name so the repeat test has something to compare, and the serial
text at +0x64 of the controller's own entry 0, the request's text cut to 11
characters (its role is *inferred*). A request whose text cannot be read
leaves the stored text unchanged, an *approximation*. The controller's own
entries are itself at 0 and, at 1, its I-brick (or, for an I-brick, its
host C-brick), with the rest empty. What fills the real table is *unknown*,
so those entries are an *approximation*.

The reply's descriptors are built the way the L1's packet builder builds
them. The integers have type ``0x00``. The index array (descriptor 4) is
referenced in place, type ``0x01``, and the record block (descriptor 5) is a
copy, type ``0x09``; the two are different bytes in one packet
(*software expectation* for the values the L1 builds, *inferred* that they reach the
wire unchanged, because the L1's USB path was not traced for a rewrite). The
low three bits of a type are the kind (0 integer, 1 bytes, 2 string); bit 3
(``0x08``) is a construction flag, "free the caller's buffer", that stays in
the type byte, and readers test the kind bits only. A data descriptor is
eight bytes: type, segment byte, 16-bit length and a 32-bit offset from the
start of the segment record, which sits 0x10 bytes before the first wire
byte. The segment byte is the 1-based number of the segment that holds the
payload, so it is 1 on both blobs of this single-segment reply
(*software expectation*: the L1's own reader returns nothing for a data descriptor
whose segment byte is 0). A reply of more than eight records would continue
into a second segment whose descriptors carry 2 (*inferred*); the model's
table never reaches that size. Ten records of 0x70 bytes would not fit the
link's 1024-byte segment either, so the model's reply is limited to eight
records and logs the rest as unimplemented, an *approximation*. The reply follows one reading of the
1.44.0 package for one controller type and is not claimed to reproduce a
real L1's.

No timeout is modelled: the PROM's own wait for the reply is its
concern. If the peer disconnects, a plain request still waiting gets the
router error reply and pending state is cleared.

.. _sgi-l1-table-exchange:

The table exchange with a peer L1
---------------------------------

Selectors 2 and 13 are the L1's exchange of module-table entries with a
peer L1 over a peer serial port (:re:`sysco software/firmware/l2/config-request-reply.md#3-what-a-real-l1-package-1-answers @7ffdccfcb15f; software expectation; software`), not requests to the L2: selector 2 goes to
port 1 and selector 13 to port 2, posted to that port's writer only when its
handles are open (*software expectation* from one reading of the 1.44.0 package for
the Fuel, Origin 300 and PE builds; which package a C-brick ships is
*inferred*). A C-brick opens ports 1 and 9, so a paired C-brick is port 1,
selector 13 is never sent, and selector 2 is sent only while the pair's
``peer`` link is set on both controllers and ``network-422`` is up on both
(*inferred*: the receiver gets a packet only through a port of its own that
is open). A controller that is not named, or is restarting, does not
answer, as for selector 6. The
peer is a direct call between the paired controllers; the RS-422 framing is
not modelled. ``sgi_l1_peer_segment`` traces each packet.

The request is one 628-byte segment: class 0 (*inferred*, the
builder's class argument), code 0, destination ``0x0ffff00e``, the sender's
task 14 word as source, six descriptors (*software expectation*): the selector as an
integer, then five byte copies, type ``0x09``, segment byte 1, length 0x70,
the sender's own entries 0 to 4. The receiver clears the five entries of the
arrival port's group, copies descriptors 1 to 5 into them, each the smaller
of 0x70 and descriptor 1's length, and sets the first entry's +0x60 to 1
(*software expectation*). Nothing is stored when the status byte is nonzero or the
arrival is not a peer port. It then answers with a response, class 1,
status 0, to the request's source word, the same selector and its own entries
0 to 4, also when it stored nothing (*software expectation* from the branch order).
The sender stores the response's entries as the group for the selector it
sent. A selector 2 or 13 request that arrives on the L2 link is answered the
same way and stores nothing; no sender of one is known (*software expectation* for the
branch, *unknown* whether any L2 sends it).

Not modelled: the follow-up that sends the opposite selector to the other
peer port after a store (what it is for is *inferred*), a second peer port,
the two-descriptor form of selector 6 (the daemon never sends it; such a
request is logged and not answered) and a reply of more than eight records,
which would need a second segment. Whether a port that is initialised but
uncabled counts as open is *unknown*; a controller with no ``peer`` sends
nothing.

The learned entries and the serial text are not migrated. Only a request
that arrived on an L2 link, or the exchange that request starts, fills them,
and a controller with an L2 link blocks migration, as does a machine that
holds one for its peer; they are cleared when the controller itself starts.

Limits
------

- There is no USB device: no descriptors, endpoint halt clearing,
  zero-length packets or 64-byte packetisation. Those are the L1's
  firmware behaviour and wait for the firmware L1.
- Attach, device-reset and endpoint-reset control messages are not
  defined; the peer learns of the L1 by the connection.
- Setting ``l2`` blocks migration and snapshots, whether or not a peer is
  connected, because the peer's state is outside the machine. The blocker
  is process-wide, so it also covers a paired L1 that has no ``l2`` chardev.
- The link state is not part of the saved device state.
