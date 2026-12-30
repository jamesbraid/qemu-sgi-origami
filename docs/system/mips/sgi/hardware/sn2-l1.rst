.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-sn2-l1:

SN2 L1: node serial link
========================

Used in the Altix 350 machine, which attaches the device to the node's 16550
through a Chardev. The device is the
node's controller link: the node :term:`PROM` and the kernel's console driver talk to
it through the node's 16550. One device serves one brick and has one link per
node (:ref:`Links <sgi-sn2-l1-links>`); the Altix 350 has one and a
four-node brick four.

.. seealso::

   :doc:`l1` describes the MIPS controller model.

The ``sgi-l1-sn2`` device (``hw/misc/sgi-l1-sn2.c``) implements an SN2
node's L1 link. It decodes the node's frames, answers the requests listed
under :ref:`Replies <sgi-sn2-l1-replies>`, forwards console text both ways and
serves DIMM serial presence detect and empty chassis and board information
areas. It
does not execute L1 firmware or supply any other board or EEPROM contents.
It shares :doc:`l1`'s frame decoder and typed-argument validator
(``hw/misc/sgi-l1-frame.c``) and nothing else: its requests, queue and
migration state are its own. The MIPS controller's product identities and
replies are not transferred to an Altix 350.

Sources
-------

The source is a reviewed, own-word account of the SN2 PROM-to-L1 link (``software/firmware/l1/sn2-prom-link-1.62.1.md`` in the sysco repository). It
identifies both stock binaries: the L1 1.62.1 Linux L1 executable, SHA-256
``22cb62871e447a394acbd662f4f49f3146580afec93839953b37a5354545bfc5``,
and the SAL 5.04 runtime in snprom 10.54's SHub 1 image.
No firmware bytes are included in QEMU.

Each protocol fact below is a *software expectation*, not a measurement
of a physical controller. The L1 image's packet receive and request-header
routines (at ``0x10df80``, ``0xc2c58`` and ``0xc2284``) establish the receive
framing and request header. The node PROM's transmit and receive routines
(at ``0x52fe0`` and ``0x53b80``) independently agree on flags, FCS
polynomial/residue, and the maximum payload. Argument encoding is recorded
in the contract but was not independently re-read in its first review.

The chips notes' L1 firmware page on the 1.62.1 packages (what the ARM
packages serve) leaves the Altix 350's controller CPU/package assignment *unknown*. The
transport does not choose a ColdFire or ARM personality. Sharing the node
protocol does not establish that all their request handlers agree.

Receive behavior
----------------

* Flags are ``7e``. A flag terminates the previous frame and starts the next;
  repeated flags carry no packet. Bytes before the first flag are ignored (:re:`sysco software/firmware/l1/sn2-prom-link-1.62.1.md#framing-hdlc-style-byte-stuffing-with-the-ppp-fcs-16 @7ffdccfcb15f; software expectation; software`).
* Escape ``7d`` causes the next byte to be XORed with ``20``. This also
  accepts escaped XON, XOFF and carriage return. As in the existing decoder,
  a second consecutive escape re-arms the first. No ``ff 03`` PPP prefix
  or protocol field is inserted or removed.
* The FCS starts at ``ffff``, uses reflected polynomial ``8408``, and has
  receive residue ``f0b8`` including the two check bytes. The transmitter
  complements the check and sends its low byte first (:re:`sysco software/firmware/l1/sn2-prom-link-1.62.1.md#framing-hdlc-style-byte-stuffing-with-the-ppp-fcs-16 @7ffdccfcb15f; software expectation; software`).
* The modeled maximum is 128 payload bytes plus two FCS bytes: the PROM's
  console writer sends frames of that size (a class byte and 127 text
  bytes), seen in a model boot. The real receiver's limit is *unknown*. An
  oversized frame, a short check, a bad check,
  or an escape interrupted by a flag is discarded and logged with
  ``LOG_GUEST_ERROR``. Discarding until the next flag after overflow is a
  bounded-buffer implementation policy, not a measured controller reaction.
* Payload byte 0 has a three-bit class and five-bit index. Class 0 requests
  have a big-endian destination at bytes 1--4, a big-endian request code at
  bytes 5--6, and the argument count at byte 7 (:re:`sysco software/firmware/l1/sn2-prom-link-1.62.1.md#frame-header-and-argument-encoding @7ffdccfcb15f; software expectation; software`).
* Argument types are ``00`` plus four big-endian integer bytes, ``01`` plus
  a NUL-terminated string, or ``80 | length`` plus that many raw bytes (:re:`sysco software/firmware/l1/sn2-prom-link-1.62.1.md#frame-header-and-argument-encoding @7ffdccfcb15f; software expectation; software`).
  Truncated arguments, unknown types and trailing bytes are rejected with
  ``LOG_GUEST_ERROR``. Exact consumption is the parser's safety policy.
* Codes ``3001``--``3003`` go to a separate assembler in the firmware.
  They are logged as unsupported chunks, not parsed as ordinary arguments.

Valid requests are logged with index, address, code and argument count under
``LOG_UNIMP``. Other classes, including console events, are also logged as
unsupported. A request with no reply below is logged and not answered, and
the VM keeps running (see :ref:`Replies <sgi-sn2-l1-replies>`). The model does not manufacture a
successful EEPROM read from plausible DIMM data.

.. _sgi-sn2-l1-replies:

Replies
-------

A reply is a class-1 frame: byte 0 is ``0x20`` plus the request's index, bytes
1--4 are the status (big-endian, 0 for success, negative for failure), byte 5
is the number of arguments, and the arguments follow in the request
encoding. The frame check is computed as for a request and only ``7e`` and
``7d`` are escaped; the node link escapes neither ``0d`` nor the flow-control
bytes. All of this is *software expectation* (:re:`sysco software/firmware/l1/sn2-prom-link-1.62.1.md#framing-hdlc-style-byte-stuffing-with-the-ppp-fcs-16 @7ffdccfcb15f; software expectation; software`; :re:`sysco software/firmware/l1/sn2-prom-link-1.62.1.md#frame-header-and-argument-encoding @7ffdccfcb15f; software expectation; software`): the L1 writer and the node's
reader were read independently and agree.

The bytes go to the node UART's Chardev, so the platform's 16550 sees them as
received characters. The model offers a byte only when the UART reports room
for it and sends the rest when the UART asks for more input, because the
real link runs at a serial rate and a 16-byte receive FIFO could not take a
whole reply at once. That pacing is an implementation policy. A reply that
has not yet been delivered is part of the migrated state and is dropped by
reset. The queue holds 1024 bytes. A reply that does not fit is dropped and
logged under ``LOG_UNIMP``; nothing stops the VM.

.. list-table::
   :header-rows: 1

   * - Request
     - Reply
     - Rating
   * - ``1005`` display text (one string)
     - Status 0, no arguments; -100 if the request has no argument, -102 if
       the first argument is not a string. The text is traced, not shown
       anywhere.
     - Software expectation (:re:`chips software/firmware/snprom/l1-requests.md#2-0x1005-display-text-prom-starting @54384fb55f09; software expectation; software`; :re:`sysco software/firmware/l1/sn2-remote-node-replies-1.62.1.md#handlers-and-replies @7ffdccfcb15f; software expectation; software`)
   * - ``1007`` event subchannel (one integer: the subchannel slot the PROM
       claimed for events, 19 on the Altix 350)
     - Status 0, no arguments; -100 if the count is not one. The L1 sends no
       events afterwards.
     - Software expectation: the PROM's runtime sends the request and takes
       exactly this reply (:re:`chips software/firmware/snprom/l1-requests.md#the-0x1007-request @54384fb55f09; software expectation; software`) (a negative status closes the slot and the kernel
       goes on without events). The real L1's own events, class-2 frames with
       header ``0x40`` plus the slot, are not known and are not sent.
   * - ``100b`` PROM version report (three integers)
     - On every link of an L1 that has processors on some link: status 0
       and no arguments; -100 if the count is not three. **An estimate, not
       the L1's behaviour**: see below. On an L1 with processors on no link
       (a router's): no reply, logged.
     - *approximation* for the estimate. What the real L1 does is not
       known, and for a TIO's request (a link with ``cpus`` 0) it is
       *unknown*: the real L1 may not answer, in which case the PROM takes
       its die path and continues. For a node's own request, silence ends
       in the PROM's die routine, which parks its boot processor
       (*software expectation*).
   * - ``0003`` rack, bay and type (no arguments)
     - Two integers: the module word ``rack << 6 | bay`` from the ``rack`` and
       ``bay`` properties (default rack 1, bay 1: 0x41), then the brick type
       from ``brick-type`` (default the letter ``O``, 0x4f). The PROM
       lowercases ``O`` to ``o``, the onboard I/O
       letter its :term:`PIC` attach accepts.
     - Layout: software expectation (:re:`chips software/firmware/snprom/l1-requests.md#3-0x0003-rack-bay-type @54384fb55f09; software expectation; software`).

       Rack and bay values: *approximation*. Any module word gives the PROM
       a valid location, and rack 1, bay 1 reads as ``001c01`` in its
       console name.

       Type letter ``O``: *inferred*. The PIC attach takes the byte from this
       reply and accepts only ``#``, ``=``, ``m``, ``o`` and ``v``, so ``F``
       or the slab fold to ``c`` would make it reject the base I/O board with
       "Unknown ioboard". ``o`` is the only accepted letter that names an
       Altix 350.

       Type ``0x35`` (the character ``5``) for a C-brick: *software
       expectation*, see :ref:`Links <sgi-sn2-l1-links>`.
   * - ``000e`` slab
     - One integer: the index of the link the request arrived on (0 on a
       one-link brick).
     - Layout: software expectation (:re:`chips software/firmware/snprom/l1-requests.md#4-0x000e-slab @54384fb55f09; software expectation; software`).

       Value (one node): *inferred*. Per link: see :ref:`Links
       <sgi-sn2-l1-links>`.
   * - ``0013`` slot
     - Two integers: the ``slot`` property, 0 by default, then the brick type as
       in ``0003``. The reply
       layout equals ``0003``'s. The PROM does not fold this letter by slab.
     - Layout: software expectation (:re:`chips software/firmware/snprom/l1-requests.md#5-0x0013-slot @54384fb55f09; software expectation; software`).

       Type letter ``O``: *inferred* as above.

       A brick type ``c`` L1 (SHub 2) answers the ``slot`` property as the
       first integer and ``0x0200`` as the second when it has processors, or
       ``0x0300`` when it has none, the base I/O blade's (chips
       ``software/firmware/snprom/io-discovery.md`` at ``75be0c51``,
       *software expectation* for the 0x0300 acceptance and *inferred* for
       its being the base I/O blade's; the PROM also accepts ``0x007b``,
       ``0x0a00`` and ``0x0e00`` and refuses others as an unknown board type,
       chips ``software/firmware/snprom/l1-requests.md`` at ``c249dff5``).
       ``0x0200`` is a model choice among the accepted values. The real
       values are *unknown*.

       The model returns ``brick-type`` unchanged (*approximation*), so an
       XG2N TIO's slot can be ``l``, ``^`` or ``b``, the letters a TIOCA
       attach accepts (:src:`snprom-10.54-shub1`, PROM 10.54 at
       ``0xffac0420``; chips ``devices/pic/README.md`` at ``ca8d2099``,
       unreviewed: *software expectation*). The letter a real XG2N reports
       is ``b`` (*inferred*, :doc:`/system/ia64/prism`).

       With ``board-type`` set, a request to controller type 0 answers that
       number in place of the letter. The SHub 2 PROM (SAL 1.54) goes on only
       for ``0x7b``, ``0x200``, ``0xa00`` or ``0xe00`` (*software
       expectation*); the Altix 4700 sets ``0x200``, SGI's code for an IP63
       blade.
   * - ``0005`` L1 firmware version
     - Three integers, 1, 62 and 1: the revision of the L1 image this page is
       read from.
     - That the SHub 2 PROM halts a system whose L1 is older than 1.50.5 is a
       *software expectation*; that the integers are major, minor and
       revision follows from its comparison.
   * - ``0016`` performance weight, ``0017`` performance limit
     - ``0016``: one integer, 192 for each processor on the link. ``0017``: two
       integers, 75000 and 0.
     - The SHub 2 PROM adds up every node's weight and halts the system, with
       "Export compliance verification failure", when the sum is above the
       limit or a node gives none (*software expectation*). The second integer
       of ``0017`` makes it print the sums. What the L1 answers and the unit
       are *unknown*. The values are an *approximation* in units of 0.00001
       weighted teraflops: 0.3 of a 1.6 GHz processor's 6.4 gigaflops, against
       a limit of 0.75.
   * - ``0009`` partition
     - One integer, the ``partition`` property (default 0).
     - Layout software expectation (:re:`chips software/firmware/snprom/l1-requests.md#6-0x0009-partition @54384fb55f09; software expectation; software`), value *inferred* (blank settings).
   * - ``0001`` debug switches
     - One integer, 0. With 0 the PROM takes its interconnect-discovery
       path.
     - Software expectation for a blank settings record (:re:`chips software/firmware/snprom/l1-requests.md#7-0x0001-debug-switches-progress-0xe @54384fb55f09; software expectation; software`). A deployed L1's
       word is not known.
   * - ``0015`` sharing mode
     - One integer, 0.
     - Layout: software expectation (:re:`chips software/firmware/snprom/l1-requests.md#11-0x0015-sharing-mode @54384fb55f09; software expectation; software`).

       Value: *inferred*.
   * - ``0012`` maximum nodes
     - One integer, 0. The PROM raises anything below 0x800 to 0x800, so
       only the status and the count matter to it.
     - Layout: software expectation (:re:`chips software/firmware/snprom/l1-requests.md#io-discovery-and-the-console-main_three-0xffad7280 @54384fb55f09; software expectation; software`). What the L1 reports is not known.
   * - ``0005`` firmware revision
     - Three integers: 1, 50, 5. The SHub 2 PROM (Altix 4700) sends it from
       its export check and halts below that revision.
     - Layout and the bound: software expectation (chips
       ``devices/shub/shub2-to-shell.md``, section 7). The value is the lowest
       one the check accepts, an *approximation*: the revision a real IRU
       controller reports is *unknown*.
   * - ``0016`` node performance weight (no arguments)
     - One integer, 1. The PROM stores -1 in each node's weight word, sends
       this request and overwrites the word only with a non-zero answer, then
       halts as "didn't return valid value" for a node still at -1, so 0 and
       -1 halt the boot.
     - Layout and the rejection of 0 and -1: *software expectation* (chips
       ``devices/shub/shub2-to-shell.md``, section 7). The value is an
       *approximation*: the real weight is *unknown*; any value up to the
       limit works.
   * - ``0017`` performance limit (no arguments)
     - Status -104 and no arguments, an error answer.
     - The PROM takes any error as "no limit" (chips
       ``devices/shub/shub2-to-shell.md``, section 7, *software expectation*);
       the L1's own answer is an *approximation*: a real reply is two integers
       and what a 4700's L1 sends is *unknown*.
   * - ``0008`` system serial
     - Status -104 and no arguments, the answer of an L1 whose serial is empty.
       The PROM falls back to a default text. The exception is a brick type
       ``c`` L1 (the Altix 4700 and the Altix 450, which share the code), which
       answers status 0, one argument of type tag 1 and the string
       ``N0004700`` with its NUL on both, because the SHub 2 PROM's console
       set-up wants a string. The text has the form the L1 accepts, a family
       letter, a digit 0 to 3 and six digits, and is a model choice.
     - The reply shape (status 0, one argument, tag 1, a NUL-terminated
       string): *software expectation* (:re:`chips devices/shub/shub2-to-shell.md#the-system-serial-number @2f9dc46508b2; software expectation; software`, for the SHub 2 PROM; the page rates it *established*).
       That the L1 answers -104 when its serial is empty, the text form with
       9999999 and 3999999 refused after the letter, and the letter ``N`` for
       the default and Vortix families: *software expectation* (:re:`chips software/firmware/snprom/l1-system-serial.md#4-the-l1-side-and-linux @2f9dc46508b2; software expectation; software`; *established* there). SGI's guide 007-4016-021
       prints ``N0000002`` for an Altix, so ``N`` with seven digits is a form
       real systems print (*established* for that printed example). Which family
       a 4700 or 450 blade belongs to, and so its letter, is *unknown* (the same page),
       so ``N0004700`` is an *approximation*. A deployed serial is not known.
   * - ``0010`` processor presence (no arguments)
     - One link: four integers, the node count 1, the processor count (the
       ``cpus`` property, 0 to 2), then the presence word and the enable word
       of the node: ``0x1``, ``0x5`` with two processors (slices 0 and 2), or
       0 with none. With ``board-type`` set, as on a blade, two processors are
       slices 0 and 1 and give ``0x3``. More than one link: the same reply on every link, with
       ``2 + 2 * links`` integers: the node count (``links``), the processor
       count summed over the links, then the presence and enable words of each
       link in slab order. The PROM tests the bit of its own processor in
       presence AND enable, indexed by its slab, and parks any processor whose
       bit is clear.
     - Layout, and the same reply on every link for a C-brick: software
       expectation (:re:`chips software/firmware/snprom/l1-requests.md#8-0x0010-processor-presence-progress-0x10 @54384fb55f09; software expectation; software`; :re:`sysco software/firmware/l1/cbrick-console-routing-1.62.1.md#node-links-one-scc-channel-per-slab @7ffdccfcb15f; software expectation; software`; sysco ``software/firmware/l1/cbrick-console-routing-1.62.1.md``
       at ``636cb83``; chips ``software/firmware/snprom/l1-requests.md`` at
       ``676d4eae``, not yet independently reviewed in this repository).

       Values: *inferred*. What a blank L1 reports is not known, because the
       real L1 reads the masks from the board. That the processor count is
       the sum over the links is *inferred*. Ten integers for four links, six
       for two: the extension past a C-brick's two links is *inferred*.

   * - ``0000`` reboot, to the controller task 3 (destination ``0x0ffff003``;
       one string, ``* rst`` or ``p <partition> rst``)
     - Status 0 and no arguments, then a machine reset request. Any other
       string is not answered.
     - Software expectation: the PROM's reboot call sends it and accepts
       any valid reply (:re:`chips software/firmware/snprom/l1-requests.md#requests-after-boot-text-commands-the-clock-and-the-event-clear @54384fb55f09; software expectation; software`). What the real L1 does with the node is not known.
   * - ``0000`` L2 probe, to ``0x1ffff003`` (the string ``version``)
     - Status ``0xffffffff`` and no arguments: this machine has no L2, so
       the probe fails (the PROM takes only status 0 as success) and the
       PROM goes on to the plain reboot request above.
     - *inferred*. A real L1 with no L2 sends a routing-error reply of a
       documented shape (a status of ``0xffffffff`` and a four-byte code)
       that the model does not reproduce; silence makes the PROM wait about
       20 seconds. The reply shape here is a choice.
   * - ``200e`` get time (no arguments)
     - Status 0 and six integers: year, month, day, hour, minute, second,
       from the machine's RTC clock in UTC (so ``-rtc`` options apply).
     - Layout: software expectation (:re:`chips software/firmware/snprom/l1-requests.md#requests-after-boot-text-commands-the-clock-and-the-event-clear @54384fb55f09; software expectation; software`).

       That the L1 keeps UTC: *inferred* (:re:`sysco software/firmware/l1/sn2-power-time-requests-1.62.1.md#time-of-day @7ffdccfcb15f; inferred; software`).
   * - ``200d`` set time (the same six integers)
     - Status 0, and the clock does not change: the controller's set-time
       helper does nothing and returns 0.
     - Software expectation from the L1 image's helper (:re:`sysco software/firmware/l1/sn2-power-time-requests-1.62.1.md#time-of-day @7ffdccfcb15f; software expectation; software`).
   * - ``0006`` EEPROM read (device id, selector, offset, length)
     - A reply is status 0, an integer with the bytes left after the read,
       and a raw block (omitted when the length is 0). Selector 4 reads a
       DIMM's 256-byte serial-presence-detect record. Ids 8, 16, 9 and 17,
       bank 0, are populated with four 512 MB single-rank modules and serve
       the Micron MT9VDDT6472A table (Table 21 of its datasheet, rev. B)
       byte for byte, 2 GiB in all, with byte 63 the sum of bytes 0 to 62.
       An L1 whose ``brick-type`` is ``c`` (the Altix 4700) serves a second
       table instead, a DDR2-style record that differs in bytes 2 (0x08), 5
       (0x60), 18 (0x18), 23 (0x50), 25 (0x00), 42 (0x69) and 63 (0xcd).
       Bytes 72 and up, which the datasheet calls variable data, read as
       zero. Every other slot, including 14, 15, 22 and 23, answers -104. A
       link whose ``dimms`` property is false answers -104 in all 16 slots
       (ids 8 to 23), whatever the selector.
       An offset of 256 or more, or a selector above 4, is -105. A selector
       other than 4 on a DIMM is -104. Fewer than four arguments is -100.
       A read of 64 bytes is the most the PROM sends and the most the model
       serves. Device 1 (the node, or a router's own board) selector 2, the
       board information area, answers status 0, the bytes left and a window of
       a 24-byte IPMI board area; selector 1 is an 8-byte chassis area. Each
       starts at the area's own first byte and sums to zero, with every text
       field empty. For both, an offset past the area is -105. Device 98 (the Prism riser, which
       a 350 asks for only when its type is ``O``) answers -104.
     - Frame and statuses: software expectation (:re:`sysco software/firmware/l1/sn2-prom-link-1.62.1.md#request-0x0006-board-and-dimm-eeprom-read-l1reqirouter-0xc9658-to-0xc9dd8-read-in-full @7ffdccfcb15f; software expectation; software`).

       No DIMM in all 16 slots, for a node with no memory: *software
       expectation* of the PROM's path for it (:ref:`Remote nodes
       <sgi-sn2-l1-remote>`).

       DIMM module: *approximation*. The DIMMs of a real Altix 350 are not
       known, so this is a part chosen so that the PROM sizes 2 GiB, with the
       datasheet's bytes.

       The 4700's DIMM record: *approximation*. It is a chosen DDR2 part
       (MT9HTF6472-like, the values of that 512 MB single-rank module's
       datasheet table), not the real node's DIMMs, which are not known. The
       PROM reading byte 5 = 0x60 as shift 0, so that four DIMMs of 512 MB
       make a 2 GiB bank, is a *software expectation* (chips
       ``devices/shub/shub2-memctl-init.md`` at ``6eeb7a46``, which includes
       ``1793bc66``) and has not been seen on a PROM run. The record is tied
       to the 4700's brick letter as an approximation: one machine uses it,
       and an explicit property would be a knob with a second user that does
       not exist.

       Node FRU contents: *approximation*. The window reply comes from the
       ColdFire handler's trace, but no source holds the contents, so every
       field is empty. That a reply starts at the area and not at the FRU's
       common header is a *software expectation*: the PROM's readers
       (``read_board_ia`` at ``0xffa84990`` and ``read_chassis_ia`` at
       ``0xffa846c0`` of SAL 5.04) take byte 1 as the area's length, reject a
       zero there, and sum that many 8-byte units. That the bytes left count
       the area alone is *inferred*. The model once served the header first;
       the PROM then read each router's record 11 times while it held that
       router's lock, about 10 s in a 16-module boot, and the other modules'
       10 s lock timeouts ended the boot (in a model run).

       Device 98 answering -104: *inferred*. It is faithful for a unit with
       the riser-absent strap, whose polarity is the inferred part.

``100b`` is the first request the PROM sends, with the integers 1, 5 and 4
(the PROM version; :re:`chips software/firmware/snprom/l1-requests.md#1-0x100b-prom-version-progress-0xd @54384fb55f09; software expectation; software`). The L1 program read sends no reply to it, and the PROM
waits three seconds, runs its fatal-error routine and parks the processor.
Published logs show PROM builds with the same wait and fatal-error code
(4.65 and 4.80) reaching the EFI banner on real machines, so something ended
the wait there, and nothing read says what. The model sends the status-0,
no-argument frame the PROM's receiver accepts, so a boot can go on. That
frame is an *approximation* with its limitation stated: it is a guess at
what ended the wait, not hardware behaviour, and a reading of a real
machine may show that nothing is sent. The answer goes to every link of an L1
that has processors on some link, including a link with none, where a TIO's
early set-up sends it. The PROM accepts the same frame there (*software
expectation*, chips ``devices/tio/word-link-shub1.md`` at ``f3955d44fb60``).
Real behaviour for a TIO's ``100b`` is *unknown*: the real L1 may not answer,
and the PROM then takes its die path and continues. Answering is an
*approximation*. Router L1s, with no processor on any link, keep their
previous behaviour by design: no reply. Each answer is traced
(``sgi_l1_sn2_estimate``) and logged under ``LOG_UNIMP``.

The requests from ``0003`` on take no arguments, except ``0006``. One sent
with arguments is not answered. Every link answers the whole table; only the
values named above differ per link.

Any other valid request is not answered either. That covers a code with no
row above, a request with a shape the row does not describe, a chunk code
(``3001`` to ``3003``) and an EEPROM read of a device or selector whose
contents are unknown. The model logs it under ``LOG_UNIMP`` with the
request code, index, destination and argument bytes, sends no reply and
leaves the VM running. It never answers with a made-up success. Console frames
(class 2) carry the PROM's text. With a ``chardev`` property the model writes
the bytes after the class byte to it, and without one it logs and ignores
them.

A byte read from that chardev goes to the node as a console input frame, one
character per frame: ``7e``, the header, the character, the CRC low then high
byte, ``7e``, with the same escaping and CRC as every other frame. The header
is the console index of the last console output with the class bits clear
(index 0 for the PROM's text, so typing ``a`` sends ``7e 00 61 c8 7d 5d 7e``).
The frame layout, the header and the CRC are *inferred* from a static reading
of the PROM's receiver (:re:`sysco software/firmware/l1/sn2-prom-link-1.62.1.md#console-input-frame-l1-to-node @7ffdccfcb15f; software expectation; software`). The real L1 forwards typed characters only in its
pass-through console mode; the model forwards them always. The PROM drops a
frame unless a console poll is outstanding, so input is only seen once it
reads the console.

.. _sgi-sn2-l1-links:

Links
-----

The ``links`` property (1 to 4, default 1) sets how many node links the
brick's L1 opens. Each link is its own Chardev (``sgi_l1_sn2_link_at()``,
``sgi_l1_sn2_link()`` being link 0) with its own frame decoder and reply
queue, so a full UART on one never holds up the other. The link a request
arrives on tells the L1 which node asked, because requests carry no node
selector (*inferred*). Link ``n`` is slab ``n``: byte-identical requests get
slab 0 on link 0 and slab 1 on link 1. All three of these are *software
expectation* of the shipped L1 1.62.1 and the PROM, which stamps each frame
with the slab and answers per link (chips
``software/firmware/snprom/l1-requests.md`` at ``676d4eae`` and sysco
``software/firmware/l1/cbrick-console-routing-1.62.1.md`` at ``636cb83``, not
yet independently reviewed in this repository; :re:`sysco software/firmware/l1/cbrick-console-routing-1.62.1.md#node-links-one-scc-channel-per-slab @7ffdccfcb15f; software expectation; software`). ``000e`` certainly reads the
slab from the request's tag; ``0010`` does not, it is the same reply on every
link (see its row). Other handlers that may read the slab were not read.
Which physical node sits on which link is *unknown*. Three and four links
extend the same rules to slabs 2 and 3, for a brick whose L1 serves four
nodes (the Altix 3700 Bx2's CR-brick; chips ``platforms/sn2/altix-3700-bx2.md``
at ``eb8c68aa``, unreviewed): *inferred*, because no L1 program for four nodes
has been read.

``brick-type`` is the type ``0003`` and ``0013`` report, for a request to the
brick's own L1 (controller type 0 in the destination word). A C-brick reports
``0x35``; the L1 takes it from the ``IP41`` product name of its board
record and opens two links for it (chips ``platforms/sn2/altix-3000.md`` at
``d1dd9dd`` and ``d95b883``, *software expectation*; :re:`chips platforms/sn2/altix-3000.md#shub-generation @54384fb55f09; software expectation; software`). That a real board record says ``IP41``
is *inferred*, and the record's contents are *unknown*. The PROM folds ``5``
to ``c`` before it builds the module word, so the kernel sees ``c``
(*inferred*). The machine decides which brick type goes with which ``links``
value: nothing in the device ties them, although the L1 opens two links for
type ``5`` and one for ``O`` (*software expectation*).

.. _sgi-sn2-l1-io-brick:

The PROM's I/O-brick request carries a controller type of 4 in bits 31:28 of
its destination word (``0x4ffff006`` against ``0x0ffff006`` for the node's own
L1): a *software expectation* from the Linux header (chips ``devices/l1/host-link.md`` at
``b14fd118``; :re:`chips devices/l1/host-link.md#target-address-word @54384fb55f09; software expectation; software`). That the C-brick L1 forwards such a request to the I/O brick's
own L1 is *inferred*. The model does not forward: with ``io-brick-type``
non-zero, ``0003`` and ``0013`` sent to type 4 answer that letter, while the
module word and the ``0013`` slot integer stay the brick's (*approximation*
of the forwarding). The default 0 answers ``brick-type``, so the Altix 350 is
unchanged. The letters the PIC attach accepts are ``#`` (PX-brick) and ``=``
(IX-brick), among others (chips ``devices/pic/README.md`` at ``4165e5f0``,
*software expectation*; :re:`chips devices/pic/README.md#where-the-ioboard-type-comes-from-and-what-an-unaccepted-one-does @54384fb55f09; software expectation; software`); the real I/O brick L1's slot integer and L1 family are
*unknown*. The mapping from word to answer differs by machine: the MIPS L1
resolves a type-4 word through an attachment, the SN2 L1 through the
``io-brick-type`` property; they converge in a shared I/O-brick layer later.
A task-6 request with any other controller type is answered as type 0 and
logged under ``LOG_UNIMP``: the real L1 ignores all of the word but its task
(chips ``software/firmware/snprom/l1-requests.md`` at ``676d4eae``, *software
expectation*; :re:`chips software/firmware/snprom/l1-requests.md#conventions-used-below @54384fb55f09; software expectation; software`), and the PROM is not shown never to send another type (a trace
once showed type 5, role *unknown*).

Each link has its own ``cpus`` (``cpus``, then ``link1-cpus`` to
``link3-cpus``, default 1 each) and ``dimms`` (``dimms``, then ``link1-dimms``
to ``link3-dimms``, default true each), and a node count shared by
the brick. A link with no processor is a headless node. A node's answers
here and its ``SH_SCRATCH2`` identity word must agree on rack, bay, slot and
slab; the PROM's duplicate-node comparison masks the type byte out, so a
differing type letter does not break it (chips ``cfca696``, *software
expectation*). Every node also needs a valid identity word (low byte
``0x6c``): any other value makes the PROM print a failure message and store a
type-0 geoid (*software expectation*, chips ``cfca696``).
``sgi_l1_sn2_identity_word_slab()`` builds the word (:re:`sysco software/firmware/l1/sn2-prom-link-1.62.1.md#the-identity-word-the-l1-writes-into-the-shub-sh_scratch2 @7ffdccfcb15f; software expectation; software`) with the
slab at bits 18:16 (slab 1 with rack 1, bay 1: ``0x0411006c``).

.. _sgi-sn2-l1-remote:

Remote nodes
------------

While the first node's PROM discovers the second node's memory it sends
requests to the second node's UART, which the L1 answers on the second link
(chips ``software/firmware/snprom/numalink-neighbours.md`` at ``b5d1c52e`` and
sysco ``software/firmware/l1/sn2-remote-node-replies-1.62.1.md`` at
``a2495e7f``, *software expectation* of the PROM, read from the shipped L1; not
yet independently reviewed in this repository; :re:`chips software/firmware/snprom/numalink-neighbours.md#requests-to-a-remote-nodes-l1-and-what-a-stub-l1-must-answer @54384fb55f09; software expectation; software`; :re:`sysco software/firmware/l1/sn2-remote-node-replies-1.62.1.md#which-requests-matter-for-a-node-with-no-dimm @7ffdccfcb15f; software expectation; software`). After the PROM has built its
record for a memory-less node it reaches that node on request slot 9: those
frames carry header byte 9 and want ``0x20 | 9`` back, and the model echoes
the request's header whatever it is. A request that goes unanswered costs the
PROM a 3.3 s wait on its own clock (:re:`chips software/firmware/snprom/numalink-neighbours.md#time-retries-failure-established @54384fb55f09; software expectation; software`). With a silent L1 the display request of
the PROM's failure routine can open on that slot and fail too, and the
failure re-enters once per free slot, up to about eleven further waits (read
from code, not run). Answering the requests avoids it, which is why the model
answers every row below.

The nine requests the PROM sends a node that has no DIMM are:

* ``0003``, ``000e`` and ``0013``, answered at once, and again after the
  record is built, because the new record's cache is empty.
* ``0006`` reads 16 DIMM records per node, bank-major. A node with no memory
  answers -104 to all 16 (``ff ff ff 98``, count 0); the PROM then marks the
  node memory-less and goes on. Otherwise the answers are SPD images with a
  valid byte-63 checksum (the model's table). Each bank's reads are followed
  by ``0003`` and ``000e``.
* ``0006`` for device 1 (the board information area) and ``0010``, sent after
  slot 81 and answered as for any node.
* ``100b`` (the PROM version, three integers), twice: once during the set-up
  and once when it sets up the I/O side. A link with no processor gets the
  estimate above too, when another link of the L1 has processors, so a TIO's
  PROM does not wait 3 s and run its die routine (*approximation*; the real L1
  may send no reply). An L1 with no processor on any link gets no reply.
* ``1005`` display text, from the PROM's failure routine and its memory-bank
  check: acknowledged, -100 for no argument and -102 for a first argument
  that is not a string.

All nine are *software expectation*. Any other request is a finding: the
model logs it under ``LOG_UNIMP`` with its link and sends no reply. It never
answers one with a made-up success.

.. _sgi-sn2-l1-console:

Console routing
---------------

With more than one link the model follows the shipped C-brick L1's console
rules (sysco ``software/firmware/l1/cbrick-console-routing-1.62.1.md`` at
``636cb83``, *software expectation*; not yet independently reviewed in this
repository; :re:`sysco software/firmware/l1/cbrick-console-routing-1.62.1.md#what-happens-to-output @7ffdccfcb15f; software expectation; software`; :re:`sysco software/firmware/l1/cbrick-console-routing-1.62.1.md#which-node-gets-input @7ffdccfcb15f; software expectation; software`). With one link the model keeps its older behaviour above: output
always shown, input always forwarded. With more than one link the console
shows nothing until the operator types Ctrl-D.

* The L1 starts outside console mode. Ctrl-D enters console mode and Ctrl-T
  returns to the prompt, as the operator mode above. Node output is shown
  only in console mode and is dropped otherwise. The model keeps one flag
  for the real L1's two non-console states, the one it starts in (left on
  Ctrl-D) and the prompt (left on Ctrl-D or on Enter after a command), and
  accepts both keys in either (*approximation*).
* Output from both nodes is forwarded in arrival order with no node tag.
  The frame's low five header bits are the node's console index.
* Typed input has one target for the whole console. Each slab has a cell
  holding the console index of its last frame. Every console frame, shown or
  dropped, writes its slab's cell and retargets to the lowest slab whose cell
  is 4, and to the sender if none is. So when both nodes print at index 4,
  keys arrive on slab 0's UART whichever node spoke last. The input frame
  carries the target's console index.
* Every machine reset, from the guest or from ``system_reset``, returns to
  the prompt with the target on slab 0, so the console needs Ctrl-D again.
  That is the model's choice: whether a node reset restarts a real SN2 L1 is
  *unknown*, and the MIPS L1 keeps running through one. The L1's own
  ``pwr d`` ends the run, and no command here turns the power on again.
* In console mode Ctrl-D is typed input and goes to the node, where it can end
  a login.
* ``check-sgi-machine`` gives the byte as ``start-input`` on each serial line
  whose L1 starts this way.

The L1's ``select`` command writes the same per-slab cell, so a console it
selects sticks until the selected slab sends another index. The model does
not implement ``select``. It also does not model: a third output-suppress
word, the Ctrl-X path that hands events to another consumer, the ``select
disable`` and ``select filter`` switches (which stop or drop node output),
and events from source task 4, which skip the console-mode test.

The following are *unknown*: the initial target (the model uses slab 0), what
a PROM that is not the partition master prints on the master-only stream,
which node of a pair becomes partition master, whether another node can bind
the ``r`` console through a later SAL call (the boot path binds it only on the
partition master, and who calls the later call is not known), and the default
of the L1's setting 8 (PPP or raw) in 1.62.1.

.. _sgi-sn2-l1-mailbox:

Mailbox front end
-----------------

A :term:`NUMAlink` router's L1 mailbox connects to a link Chardev as the node UART
does, so the frame code is shared. A mailbox passes frames in 64-bit words
of eight bytes padded with ``7e``, and takes replies the same way (*software
expectation*, chips ``software/firmware/snprom/numalink-neighbours.md``; :re:`chips software/firmware/snprom/numalink-neighbours.md#the-routers-l1-mailbox-s2-row-6 @54384fb55f09; software expectation; software`). The
decoder already ignores repeated flags, and the reply queue hands out only
what the consumer says it has room for, so a word-at-a-time consumer works
unchanged. Such an L1 is one link, ``cpus`` 0, with no ``chardev`` console
(no processor runs behind a router's L1, so it gets no console line). What
that L1 answers for module id, slot and slab is a stand-in choice: the
router's L1 index and its L2 address are not printed. *approximation*.

Integration and state
---------------------

A platform selects ``CONFIG_SGI_L1``, creates a ``sgi-l1-sn2`` device with
the ``rack``, ``bay``, ``partition``, ``cpus``, ``dimms``, ``links``,
``brick-type``, ``io-brick-type``, ``board-type`` and per-link ``link1-cpus`` to
``link3-cpus`` and ``link1-dimms`` to ``link3-dimms`` properties and an
optional ``chardev`` for the console, realizes it, and connects each node's
16550 to the chardev the device creates for it (type ``chardev-sgi-l1-sn2``,
returned by ``sgi_l1_sn2_link_at()``) through that UART's ``chardev`` property.
The controller has no MMIO registers. The platform owns UART spacing, interrupts and mapping. SAL
5.04 uses an eight-byte register stride at local address
``0x8000000ffed40000`` (:re:`chips software/firmware/snprom/l1-requests.md#the-link-start-before-the-first-request @54384fb55f09; software expectation; software`); a separate scan accessor's shift by six is not this
UART's stride.

The receive callback runs synchronously under the UART's BQL. Device reset
clears partial-frame, escape and overflow state, the reply queue and the
operator mode. The device's own migration section (``sgi-l1-sn2``, version
1) carries those fields for link 0 and the typed-ahead operator line. A
subsection (``sgi-l1-sn2/links``) carries link 1 and the console target, and
is sent only by a brick with more than one link, so a one-link stream is
unchanged. A second subsection (``sgi-l1-sn2/upper-links``) carries links 2
and 3 and is sent only by a brick with more than two. The shared decoder
checks the FCS at the closing flag, so a frame may continue across migration,
including between the two bytes of an escape.

Node identity
-------------

``sgi_l1_sn2_identity_word(rack, bay, partition)`` in
``include/hw/misc/sgi-l1-sn2.h`` builds the 64-bit word the PROM reads from
SH_SCRATCH2: rack bits 8:0 in bits 34:26 and rack >> 6 in 35:32, bay in
25:20, partition in 15:8 and ``0x6c`` in 7:0. The device does not store the
word anywhere. The platform decides where it goes, and builds it from the
same three numbers it gives the device. The layout follows the shipped L1
firmware; the rack, bay and partition values are a choice, an
*approximation*.

Model limits
------------

The reply header and the replies above follow the reviewed contract. The
console frame class and index values and the event payload are *inferred*.

Firmware revision requests are unsupported rather than borrowing another
product's behavior. A request that needs one is not answered, as above.

The operator's L1 command interface is modelled to the one command that ends
a run. Ctrl-T on the console enters L1 mode; the line ``pwr d`` and a return
then asks for a machine shutdown, and the model prints nothing: no prompt, echo
or error text is sourced. Ctrl-D leaves the mode, and Backspace edits the line.
Any other line is logged under ``LOG_UNIMP`` and the console goes back to
typed input. The mode and the
Ctrl-D exit are an *approximation*: the keys follow the MIPS L1 profile, and
what the SN2 L1 prints is *unknown*. The node's power-down request (SN_SAL
system power-down) sends the L1 nothing (*inferred*), so the guest spins after
the kernel prints ``reboot: Power down`` until the operator types ``pwr d``.
Whether hardware does the same is not known.

A guest ``reboot`` does not reach a machine reset yet (in a model run: Red Hat
Enterprise Linux 5.11 on the Altix 350 in three runs, SUSE Linux Enterprise
Server 9 with the ProPack 4 SP3 kernel on the 350 and on the 3300 in one run
each). Each run printed "Restarting system." and ended with QEMU exiting, after
the SHub refused a store the PROM made to its interrupt register and the
processor checkstopped, so no machine reset ran and the reboot request above
was not seen. The Reset sections of the :ref:`Altix 350 <altix350>` and
:ref:`Altix 3000 <altix3000>` pages give the store and the cause, which is
*inferred*. The tests below pin the L1's side of the request in the model: the
reply goes out of the link the request came in on, then a machine reset is
requested (reply: *software expectation*, reset: *approximation*; that the real
PROM accepts the reply is *inferred* until a run gets that far).

Tests
-----

``tests/unit/test-sgi-sn2-l1.c`` tests the actual chardev, malformed input,
resynchronization, reset and partial-frame migration without guest firmware.
The test checks every reply byte for byte, including the wire vector for a
status-0 reply that the PROM-side contract gives, a receive FIFO that takes
four bytes at a time, a reply held by a full FIFO across reset and
migration, and that a request with no known reply is logged, gets no
reply and does not stop the VM.

The Altix machine tests send ``* rst`` and ``p 0 rst`` through a node's 16550.
With the reboot action set to shutdown they read the status-0 reply bytes and
check that the guest asked for it; by default the request is a machine reset,
which also clears an unread reply, so those cases check the reset event
instead. On the 3300 and the Bx2 the request arrives on a node other than the
first, and the reply is read from that node's 16550 with the others empty. The
``version`` probe gets status -1 there and no reset.

The brick tests add a two-link L1 and check: slab 0 and 1, type ``0x35`` and
the same all-slab ``0010`` reply for the same bytes on both links; the 16 DIMM
reads with no DIMM (-104) and with checksummed images; the same reply to
``100b`` on a link with no processor as on one with, and -100 for a wrong
count on both; no reply to ``100b`` on a router's L1; ``1005`` (with the
-102 case), the board area, ``0003`` and ``0010`` on request slot 9 of the
second link, including a headless slab; an unlisted request refused with its
link in the log; console routing (output only in console mode, keys to slab 0
when both print at index 4, retargeting, a frame dropped at the prompt still
retargeting, Ctrl-T, reset); migration with a frame in flight and with a
queued reply on link 1; that only a brick of more than one link carries the
links subsection; independent reply queues; and a mailbox consumer that sends and
takes eight-byte words.

A four-link brick checks that each link answers ``000e`` with its own slab,
that ``0010`` is ten integers with per-link presence, that each link's
``dimms`` reaches its own node, that keys follow the lowest slab at console
index 4 over all four slabs, that a frame in flight on slab 3 and a reply
queued for slab 2 survive migration (the ``upper-links`` subsection is sent),
and that the ``version`` probe is answered on each link. Three links have no
fourth link, and ``links`` of 5 or a ``link2-cpus`` of 3 on a brick with that
link refuse to realize. Three links carry the ``upper-links`` subsection and
migrate slab 2, and four links with every per-link property unset answer for
one processor and DIMMs per node.

The I/O-brick tests send ``0003`` and ``0013`` with controller type 0 and 4 on
every link of a four-link brick: type 4 answers ``io-brick-type`` and type 0
``brick-type``, with the module word and slot integer unchanged, and an unset
``io-brick-type`` answers ``brick-type`` for both. A controller type of 3 gets
the brick's answer and a ``LOG_UNIMP`` line.
