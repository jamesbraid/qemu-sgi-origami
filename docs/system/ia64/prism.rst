.. SPDX-License-Identifier: BSD-3-Clause

.. _prism:

Prism
=====

The Prism is SGI's Itanium 2 visualization system: Altix compute modules on
NUMAlink with an XG2N graphics module, whose TIO chip carries a TIOCA bridge
and the graphics boards. The ``prism`` machine builds a test configuration of
two modules so that the stock SHub 1 PROM can run to the point where it
discovers the TIO and attaches the TIOCA. One guest image has been booted
on it: the T2/Linux live ISO of October 2026, kernel 7.3.0-epic1-SN2-GPU,
started by ``tools/origami run linux`` with 4 processors on 2 nodes. It
reached the ``Madison login:`` prompt, and passed the console assertions of
``tools/origami test boot-repeat``, in two Origami runs,
``linux-20261205T105451-c78a07`` and ``linux-20261205T123446-aae6fd``
(in a model run: 34 and about 33 minutes from launch, host load about 150 to
320). A third run, ``linux-20261205T100202-6d3516``, also reached the prompt
but failed those assertions, because one pattern did not allow for the colour
codes inside the welcome banner; the pattern has been fixed since. The image's root
account has an empty password that its PAM refuses, so no command ran in
the guest, and no other image has been run. Of the PROM-only runs below,
only the last reaches the PROM's EFI shell prompt, on this model.

Facts are rated *established*, *observed*, *software expectation*,
*inferred*, *approximation* or *unknown*, as on the other SGI pages. Every
Prism fact below that comes from the PROM or from Linux is a *software
expectation*, not a fact about the hardware: no Prism specification is held
and no Prism has been read.

Sources
-------

- SGI's package statement for snprom 10.54 build 70399 (SAL 5.04) assigns
  ``shub1snprom.bin`` to the "Prism Rackmount" and "Prism Deskside"
  (*established* as the image assignment; that the Power and Team racks are
  what it calls "Rackmount" is *inferred*). That makes the node chip the
  SHub 1 of :ref:`sgi-shub`, and the image the one the Altix 350 runs.
- chips ``devices/tio/prom-access-shub1.md`` at ``66230170`` (SAL 5.04, not
  independently reviewed): what
  the PROM reads and writes on a TIO and a TIOCA, as the TIO and TIOCA pages
  (:ref:`sgi-tio`, :ref:`sgi-tioca`) take it.
- The Prism user's guide (007-4701-003, printed pp. 28 to 43 and Tables 3-1
  and 3-2) for the modules and the printed rackmount limits, and the
  performance guide (007-4751-001, printed p. 19) for the ``gfxtopology``
  sample line, which names no L1 type letter.

.. _prism-machine:

The machine
-----------

``-machine prism,node0-flash=...,node1-flash=...`` builds two modules:

- the base compute module: node 0 (a SHub 1 and two processors, 2 GiB), its
  L1 with type letter ``O``, and a PIC on the node's XIO port with the IO9
  card, as the Altix 350's riser (:ref:`altix350`). The IO9 is the optional
  card of the guide (007-4701-003 printed p. 31, *established*); the standard
  IO10 has no model;
- the XG2N graphics module: node 1 (a SHub 1 and two processors, 2 GiB), its
  L1, and one TIO on the node's NI1 with one TIOCA on corelet 2 and no card
  on the TIOCA's bus. Corelets 0, 1 and 3 hold nothing and read as the TIO
  models them (:ref:`sgi-tio`).

One NUMAlink cable joins node 0's NI0 to node 1's NI0, and one joins node 1's
NI1 to the TIO's port 0. This is a test configuration and not a printed
system: the guide prints rings of modules (Table 3-1) and shows no cable end
for a TIO, so which port of which node a Prism's TIO uses is *unknown*, and the
choice here is an *approximation*. Figures 3-1 to 3-3 of the guide, or a Prism
boot console, would settle it. The two modules sit in rack 1, bays 1 and 2,
and every L1 reports partition 0, which the machine does not let a launch
change: the PROM's reset path with no L2 sends nothing and parks when an L1
reports another partition (*software expectation*).

The XG2N's L1 opens two links. Link 0 is the node's UART, as on every node.
Link 1 is the TIO's controller word link at ``0x9003_8000``: the machine sets
the TIO's ``chardev`` to it, so a word the PROM writes there reaches this L1
and the L1's reply comes back through the TIO (:ref:`sgi-tio`). That a TIO
shares its module's L1, and which link it uses, is *unknown*; the choice is an
*approximation* that gives the word link an L1 that answers as the node's does.
Link 1 reports no processor and no memory. A multi-link L1 starts outside
console mode (the L1 model's rule for several links), so the XG2N's
console, the second ``-serial``, prints nothing until it gets Ctrl-D. With that
sent before the start, the PROM on node 1 printed its version banner, memory
tests and NUMAlink discovery there, up to "Waiting for peers to complete
discovery.... DONE", and nothing more by the time node 0 reached ``Shell>``.
Without it the line stayed empty (in a model run, one run each).

The XG2N's pipe, the two functions of an ATI R420 card (FireGL X3-256), is fitted by default,
on the TIOCA's PCI bus, which is named ``tioca-pci``. It is the catalogue's one
graphics slot, ``xg2n-pipe``, at ``bus=tioca-pci,addr=0``, as the Onyx 4's
pipes are slots of its G2 (:ref:`sgi-sn-graphics-pipes`). ``-vga none`` leaves
it out, and a ``-device ati-r300,bus=tioca-pci,addr=0,product=x3`` (or ``x2``,
an R350) replaces it, taking the slot's facts for what it leaves unset. What the pipe presents, and
the facts the slot gives it, are on :ref:`prism-graphics`.

The machine refuses:

- any ``l1-type-code`` for the XG2N (module 1) but 108, 94 and 98, a value for
  any other module, and the bare ``l1-type-code=108`` (below);
- ``nodes`` other than 2;
- any ``-m`` other than 4 GiB (2 GiB a node, an *approximation*) and any
  ``-smp`` other than 4, two processors on each node;
- ``-numa``, with the generic message of a machine that has no NUMA support,
  and direct kernel loading;
- ``-bios``, as the multi-node Altix machines do: bind ``node0-flash`` and
  ``node1-flash``, each holding the PROM, and bind both or neither (only a
  qtest may start with neither). A ``node0-flash`` that ``-drive if=pflash``
  also backs is refused too; no test covers that refusal.

``emu-id=`` and ``mac=`` give the IO9 NIC its station address. The processor
is ``madison-1600-3m`` as on the Altix machines (*approximation*: the
processors Prism modules shipped with are *unknown*).

Each node holds two processors. The guide prints the XG2N's node board with
zero or two processors, and a base module with an XG2N alone as holding at
most 4 processors and 48 GB (007-4701-003 printed p. 32, PDF p. 54). Its Table
3-1 (printed p. 60, PDF p. 82) is the table for Power Systems, the ring
topology, with 4 to 8 processors, so the 4-processor minimum is the Power
System's: Team Systems are Table 3-2. The pages were read directly in the PDF,
and the printed content is *established*. That the XG2N of the smallest build
holds two is *inferred* from those; both printed counts are possible, and
which shipped is *unknown*. Two were chosen because with none the PROM printed
that it was initializing a headless node and then took a bus error on a store
in runs 1 and 4, and that exit did not recur with two in run 5. Why the store
vanished is not *established*: run 5 changed nothing else, but it is one run.
The count is an *approximation*.

The machine builds its wiring itself and reads the catalogue only for its
graphics slot. The catalogue describes it so that
``qemu-sgi-machine-init`` can make the two flash stores; the flash part
refuses a store of another size. The base module's node board is the Altix
350's; the XG2N's board name is *unknown*, so the model gives it the same
SHub 1 node (an *approximation*).

.. _prism-l1-type-code:

The XG2N's L1 type
------------------

The PROM attaches a TIOCA only when its L1 answers request ``0x0013`` for the
TIO's NASID with ``l`` (108), ``^`` (94) or ``b`` (98) and the TIO's revision
is 2 or more; any other letter prints "ignoring board type" and attaches
nothing (*software expectation*: the stock PROM, firmware registry entry
``firmware/snprom-10.54/shub1snprom.bin``, SAL 5.04, SHA-256
``51ccf9ad830b85ee6c88d6d73d2512322a86454e63db51c57454679283a34617``, whose
request routine is at ``0xffac0420`` as :ref:`sgi-sn2-l1` cites it; chips
``devices/tio/prom-access-shub1.md`` at ``66230170``).

The default is ``l``. The PROM numbers a TIOCA's PCI segment from the letter
and the TIO's slab: on a single module ``l`` gives 5 or 6, and ``^`` and ``b``
give 7 or 11 (*software expectation*, chips
``platforms/sn2/prism-pipe-enumeration.md`` at ``5c4a19ce``). The 2019 boot log
of a real Prism lists its pipe at ``0006:00:00.0``, which only ``l`` gives, so
its XG2N reported ``l`` (*inferred*: the log prints neither letter nor slab).

No document names the letter. The L1 and L2 guide's brick-type table has no
XG2N (007-3938-004 printed p. 47, *established*). The performance guide's
``gfxtopology`` sample line (007-4751-001 printed p. 19) gives no evidence for
it: ``g @ 001c02/1/agp/0a`` is the pipe's location, with ``g`` gfxtopology's
own pipe-location marker and not an L1 type letter, and ``c @ 001c02/0`` is
the pipe's logically closest CPUs. Both point at the same brick, 001c02 (rack
1, slot 2, the brick ID from the L1 display). The guide's page does not name
the XG2N and shows no L1 type letter (*established* as printed). The value 99
(``c``) is not in the attach set and is refused. A real Prism's L1 reply would
settle it.

``l1-type-code`` has the shape of the other slotted settings
(``chassis-eeprom``, ``board-eeprom``: :ref:`sgi-properties`): a list property,
one entry a module, set as ``l1-type-code.0=,l1-type-code.1=108`` (an empty
entry is a gap, as the launcher writes one for the other slotted settings).
Entry 1, the XG2N's, is the L1 type letter as a decimal integer: 108 (``l``),
94 (``^``, which needs no shell quoting as a code) or 98 (``b``). Entries are
decimal only: ``0x6c`` is refused, where the MIPS machines' scalar
``l1-type-code`` is a ``uint8`` that takes ``0x41``. Entry 0 must stay empty and
there is no entry 2: the base module's L1 keeps ``O``, the letter its PIC
attach accepts (*software expectation*). Any other value, and a non-integer, is refused. A test runs all
three legal values. The bare ``l1-type-code=108`` is refused.

The name therefore has two shapes across machine types, a known difference and
not a defect. On the MIPS machines ``l1-type-code`` is one scalar for every
node's L1; on the Prism it is a list, one entry a module, because only the
XG2N's L1 takes it. ``query-sgi-machines`` therefore has a definition for each:
``l1-type-code`` and, for the list, ``xg2n-type-code``.

Which L1 answers the TIO's request is *unknown*: how the PROM reaches the L1
for an odd NASID is not decoded. The model answers on the XG2N node's L1, an
*approximation*; only a capture of the L1 link of a Prism would test it. The
runs below do not show the request.

The TIO's revision is fixed at 2, the lowest the PROM attaches (an
*approximation*). The discriminating run is the PROM's: with revision 2 the
TIOCA attaches and no "Ignoring probe of rev 1 CA bus" line is printed. No run
below printed that line, but the TIOCA saw no access in any of them either, so
the attach is not shown.

Out of scope
------------

A second pipe on the XG2N (one TIOCA is fitted, the guide's second pipe's
wiring being *unknown*), the TIOCA's GART and aperture, the Deskside, the Team
topology, the ImageSync and USB cards, and the standard IO10 card have no
model. The only disk path is the base module's IO9 ISP12160, as on the Altix
350.

Model runs
----------

Nine runs of the stock ``shub1snprom.bin`` (SAL 5.04) from reset, in this
order: runs 1 to 4 on builds with ``-smp 2`` and ``-m 4096`` (the XG2N node
had no processors), runs 5 to 9 with ``-smp 4``, all with the XG2N's code 108
(runs 1 to 5 spelled ``l1-type-code=108``, the property's earlier, scalar
form; runs 6 to 9 ``l1-type-code.0=,l1-type-code.1=108``), with the two
flash stores built for two Altix 350 modules, as the functional test
:ref:`below <prism-functional>` does. Runs 1 to 3 differ in what the TIO
answers, and run 4 also in the XG2N's L1. Runs 1 to 8 did not reach ``Shell>``. Runs 1 to 4
each ended itself on a
bus error on an 8-byte store of the PROM's, which the model logs after
"firmware fatal-error exit: PAL reported a fault" (in a model run): to physical
``0x8920000000`` in runs 1 and 4 and ``0x920000000`` in runs 2 and 3, for a
reason that is *unknown*. Node 1's console stayed empty and the TIOCA saw no
access in any run. None of
"ignoring board type", "Ignoring probe of rev 1 CA bus", "No TIO lboard" and
"Unable to find host" was printed in any run (in a model run).

Run 1, with the TIO refusing every access, printed, among the usual PROM
lines::

    Discovering NUMAlink connectivity .........  cache_advert: timed out locking 0x21 from module/001c01/slab/0/node
    cache_advert: tio unlock 0x21 from module/001c01/slab/0/node failed
    discover_object: vector 0x21 from module/001c01/slab/0/node failed: Rtr is not replying--may be dead.
    DONE
    Found 2 objects (2 chipsets, 0 routers, 0 iochipsets) in 32695561 usec
    Waiting for peers to complete discovery....  DONE
    shub_port_status: vector 0x0/0 NI1 from module/001c01/slab/0/node failed: Hub got HW err accessing rtr.
    Initializing headless node module/001c02/slab/0/node

and then took the bus error. The TIO refused eight 8-byte reads of
``0x901d0188`` and eight writes of 0 each to ``0x901d0180`` and
``0x901d0000``. The count has no iochipset, so the TIO was not counted
(in a model run); that the PROM gave it up when its lock timed out is *inferred*.

Run 2, with the TIO answering that lock pair, stopped at 16 refused reads:
``0xd0001040`` eight times, then ``0x90038080`` eight times. Its console
ended with::

    Discovering NUMAlink connectivity .........  tio_port_status: vector 0x21/0 NI0 from module/001c01/slab/0/node failed: Rtr is not replying--may be dead.
    tio_port_status: vector 0x21/0 NI1 from module/001c01/slab/0/node failed: Hub got HW err accessing rtr.

Run 3, with the TIO also answering the link-quality words and the controller
status word, printed the NI1 line alone: the NI0 line is gone (in a model run). It
stopped after 30 seconds. The model logged one lock read, four link-quality
reads and two reads of ``0x90038080``. The L1's display trace of runs 2 and 3
shows ``001c01#0:ERR 8d`` (in a model run); what it reports is *unknown*.

Runs 2 and 3, where the TIO answered, got less far than run 1, where it did
not (in a model run). They printed none of the discovery line's "DONE", the
"Found N objects" line, the "Waiting for peers" line and the headless-node
line that run 1 printed, though the TIO's first refusal came later in them.
They are not progress. Why is *unknown*; a trace of what the PROM waits on
after the last line of run 3, or a run with the writes below answered, would
settle it. Why the NI1 line stays in runs 2 and 3 is also *unknown*: the line
the SHub's own NI1 printed earlier in each run (``vector 0x0/0 NI1 ... Hub got
HW err accessing rtr``) has the same text.

The first unsupported access of run 3 is the TIO's, an 8-byte write at
global-window offset ``0x90038000``: ``sgi-tio: unsupported write at
0x890038000 size 8 value 0x30006f0ff0f057e: register not modelled``. The PROM
writes that value eight times, then ``0x7e7e7e7e7e7e2769`` eight times, each
also unsupported. The SHub logs each as a vector request that "got no
reply". These are the run's only 16 TIO refusals, and none at ``0x901d0188``
or ``0x901d0180`` appeared (in a model run). A second start under gdb, stopped on
a write of that offset, put the access at ip ``0xffa0e650`` (in a model run,
bundle granularity), the bundle the earlier accesses and the final bus error
also reported, so it is a shared access routine, not the caller.

``0x9003_8000`` is the base the TIO page puts the system controller's word
link at, on the layout of the SHub 2's (*inferred*); the writes are the
PROM's first use of it that runs 1 to 3 showed. What the two values are,
whether the PROM expects a reply, the caller of the access routine, and
whether the refusals cause the PROM's final store are *unknown*.

Run 4 changed two things at once: the XG2N's L1 now opens two links, and the
TIO's controller word link is wired to the second (the machine, above). The
second link changes what the node's own link sees: the L1's node-count reply
goes from one node to two, and the L1 starts outside console mode, so node 1's
console text is held back (rules of the L1 model, not observations of a
Prism). Its result therefore cannot be attributed to the word link or to the L1
change alone, and a run with only one of them would settle which moved the
PROM. It printed::

    Discovering NUMAlink connectivity .........  tio_port_status: vector 0x21/0 NI1 from module/001c01/slab/0/node failed: Hub got HW err accessing rtr.
    DONE
    Found 3 objects (2 chipsets, 0 routers, 1 iochipsets) in 96840 usec
    Waiting for peers to complete discovery....  DONE
    shub_port_status: vector 0x0/0 NI1 from module/001c01/slab/0/node failed: Hub got HW err accessing rtr.
    Initializing headless node module/001c02/slab/0/node

and then, after 12 seconds, the bus error (in a model run). The count has one
iochipset where run 1's had none; that it is the TIO is *inferred*. The TIO
logged no refusal and no dropped word, one lock read, four link-quality reads
and ten reads of ``0x90038080``, and the TIOCA saw no access (in a model run).
Node 1's console file stayed empty, which says nothing: the L1 holds that
console back outside console mode.

The XG2N's L1 received five requests on link 1, all for address
``0x0ffff006`` and with no arguments: codes ``0x0003``, ``0x000e``,
``0x0013``, ``0x000e`` and ``0x0009`` (in a model run). They are the first the
PROM sent over a TIO word link; the base module's L1 saw these codes too,
among others, on its node link. None was logged as unsupported, so the L1
answered each; what the PROM did with the answers is *unknown*.

The first unsupported access of run 4 is the SHub's, an 8-byte write at
``0x120000000`` of value ``0x1000100000000``: ``firmware fatal-error exit: PAL
reported a fault``, the same line that ended the earlier runs. A second start
under gdb, stopped on that write, put it at ip ``0xffa0e650`` (in a model run,
bundle granularity), the bundle of the bus error that follows. Why the PROM
faults, what the fault is, and whether it depends on the TIO or on the
headless node it was initializing, are *unknown*.

Across the runs: run 1, with the TIO silent, printed "Found 2 objects" with no
iochipset and the headless-node line. Runs 2 and 3, with the TIO answering,
got less far and printed neither. Run 4, with the word link and the L1's second
link, printed "Found 3 objects" with one iochipset, then the headless-node
line, which is as far as run 1 went, with one iochipset counted for the first
time. Run 5, with two processors on the XG2N node, did not take that bus error
and stopped on a TIO read instead (below). Runs 1 to 8 did not reach ``Shell>``.

Run 5 changed one thing against run 4: the XG2N node's processor count, 0 to 2
(the machine's minimum, maximum and default ``-smp`` moved from 2 to 4 with
it), in one run. It printed "Found 3 objects (2 chipsets, 0 routers, 1
iochipsets) in 43747 usec" and "Waiting for peers to complete discovery....
DONE"; its console capture ends there, with no "Initializing headless node"
line. QEMU ended itself after 18
seconds, without ``Shell>``. The run's first unsupported access, and its only
TIO one, is ``sgi-tio: unsupported read at 0x950031500 size 8 value 0x0:
register not modelled``, followed by ``ia64: bus error on load of 8 bytes at
0x8000004950031500 (physical 0x4950031500) ip=0x00000000ffa0e140``
(in a model run); a second start under gdb put the read at CPU 0, ip ``0xffa0e140``,
through the SHub's remote access path (in a model run, bundle granularity). The
TIO answered the lock read 34745 times (once in run 4). Node 1's console file
stayed empty, which says nothing for the reason above. What the register at
``0x950031500`` is, why the earlier store vanished with two processors, and
whether the XG2N's NASID 2 window plays a part were not tested and are
*unknown*.

Run 6 ran the machine as it is in this page: two processors on each node (as
run 5), the TIO logging its lock-read note once, and the XG2N's code set
through the list property. By design only the processor count could move the
result (the same in runs 5 and 6); the other two change a log line and the
property's spelling. Run 6 stopped on the same access as run 5 after 24
seconds: the same one ``sgi-tio: unsupported`` line, ``unsupported read at
0x950031500 size 8 value 0x0: register not modelled``, the same bus error and
``ip=0x00000000ffa0e140`` in the log line (in a model run; no second start under
gdb was made). The two consoles differ: run 6 has a last line that run 5's
capture lacks, ``Initializing headless node module/001l02/slab/1/xtalk``, which
names the XG2N's ``xtalk`` and not the node of runs 1 and 4; the two node
banner lines appear in a different order; and the "in N usec" figure of "Found
3 objects" differs (43055 against 43747). Whether run 5 reached that line
before its exit is *unknown*; that the line's absence from run 5's capture was
the capture's is *inferred*, not shown. No "ignoring board type", "Ignoring
probe of rev 1 CA bus", "No TIO lboard" or "Unable to find host" printed, there
is no "N CPUs on 2 nodes found" line, and no ``Shell>`` (in a model run). The TIO
logged its lock-read note once (34745 times in run 5); the SHub's own note, a
different line, 9546 times. The XG2N's L1 saw 44 requests on its node link and
6 on link 1. Run 6 got as far as run 5 did. That the log and spelling changes
did not move that result is *inferred*, not shown: run 6 reached a console line
run 5's capture lacks and took 24 seconds against 18, and the log volume
differs (run 6's log was 125 MB; run 5's held 34745 lock notes to run 6's one),
which can shift host timing.

Run 7 ran run 6's command on this
branch plus one commit that is not part of it, ia64-qemu's ``4de88072b558``
("hw/misc/sgi-l1-sn2: answer the PROM version report on a TIO's link"). It
makes the XG2N's L1 answer the PROM's ``0x100b`` version report on link 1, the
TIO's, which has no processor while link 0 has two; run 6 left it unanswered.
That commit is the only change against run 6. The L1 answered the request with
the model's estimate (the reply bytes were not traced) and the PROM did not
take the node-die path: no bus error at ``0x...50031500`` (in a model run). It
went on to send 17 requests on link 1 (6 in run 6), and node 0's console ends
on ``Discovering local I/O on nasid 0 .........`` where run 6's ended on the
headless-node line. "Found 3 objects (2 chipsets, 0 routers, 1 iochipsets)"
printed as in run 6 (53615 usec against 43055).

QEMU ended itself after 30 seconds, without ``Shell>``. The run's only
``sgi-tio: unsupported`` line, and so its first, is ``unsupported read at 0x0
size 4 value 0x0: no corelet linked``, followed by ``ia64: bus error on load of
4 bytes at 0x8000004000000000 (physical 0x4000000000) ip=0x00000000ffaaef80``
(in a model run). A second start under gdb put the read at ip ``0xffaaef80``, with
``0xffaaebb0`` in ``b0`` (in a model run, bundle granularity; the routine was not
identified). No "ignoring board type", "Ignoring probe of rev 1 CA bus", "No
TIO lboard" or "Unable to find host" printed, and there is no "N CPUs on 2
nodes found" line. What the PROM reads at offset 0 of the TIO's corelet 0,
which the machine leaves unlinked (the TIOCA is on corelet 2), and whether a
real TIO's controller answers the version report at all, are *unknown*.

Run 8 ran run 7's command on this branch with the commit "hw/ia64/sgi-tio:
answer 4-byte corelet ID reads" and the same extra L1 commit, and nothing else
changed. The TIO answered the 4-byte reads at offset 0 of corelets 0 and 1 with
0 and one log line each, and the TIOCA on corelet 2 was probed (in a model run; the
0 is an *approximation*). Node 0's console went on past run 7's last line:
"Discovering local I/O on nasid 0" completed, "Checking partitioning
information" printed ``DONE``, and the last line is "Erecting partition fences"
(in a model run).

QEMU ended itself after 15 seconds, without ``Shell>``. The run's only
``sgi-tio: unsupported`` line, and so its first, is ``unsupported write at
0x8d0002010 size 8 value 0x0: register not modelled``, followed by ``ia64: bus
error on store of 8 bytes at 0x80000048d0002010 (physical 0x48d0002010)
ip=0x00000000ffa0e650`` (in a model run). A second start under gdb put the store at
ip ``0xffa0e650``, with ``0xffa0c660`` in ``b0`` (in a model run, bundle
granularity; the routine was not identified). What sits at offset
``0xd000_2010`` of the TIO's global window, and what the PROM expects it to
answer, are *unknown*.

Run 9 ran run 8's command on this branch with the commit "hw/ia64/sgi-tio: add
the NI port reset-enable registers" and the same extra L1 commit, and nothing
else changed. The TIO now stores the two 8-byte words at ``0xd000_0010`` and
``0xd000_2010`` (reset 1), and run 8's store of 0 to the second was accepted.
"Erecting partition fences" printed ``DONE``; the console went on through
"Checking for disabled components", "4 CPUs on 3 nodes found." and the loads of
the SAL runtime, Bios Emulator and EFI, then printed the Altix IO topology table
and the EFI 1.10 boot manager, and its last line is ``Shell>``, 51 seconds into
the run, where the runner stopped QEMU (in this model run). The run has
no ``sgi-tio: unsupported`` line. Its 43 ``sgi-pic`` unsupported lines, reads
at ``0x290`` and ``0x8`` and writes at ``0x20``, ``0x120`` and ``0x200`` to
``0x218`` of the widget-mmio of both heads, are the first the page records
(in a model run); no earlier run got as far as the EFI start. That the PROM reaches
``Shell>`` shows what the PROM needs from this model, not what a real TIO does
with those registers.

Timer-tick message under host load
----------------------------------

A Linux guest (the 7.3.0-epic1-SN2 kernel, booted to a shell with 4 CPUs) can
print ``Oops: timer tick before it's due`` on its console. It is a stale
tick, not a model fault (in a model run): a timer interrupt that became pending
while the previous tick was still in service is delivered after the
end-of-interrupt, though the handler has already armed a newer ``cr.itm``.
In a 10-minute run on a heavily loaded host 330 of 408,328 accepted timer
interrupts were stale and the guest printed the line 27 times. With
``-icount shift=0,sleep=off`` (60 s of guest time) there were none. The
guest carries on and keeps its jiffies. Prism needs at least 4 CPUs, so
``-smp 1`` cannot be used to avoid it.

.. _prism-functional:

Functional test
---------------

``test_prism_prom.py`` (thorough) takes the image from
``$QEMU_TEST_SGI_ASSET_DIR/firmware/snprom-10.54/shub1snprom.bin``, or from the
file ``PRISM_PROM`` names, and skips, naming the path it looked at, when
neither exists. It runs the PROM from reset on the machine, logs how it stopped
(the last console and log lines) before it asserts, and asserts the SAL banner and the start of
"Discovering NUMAlink connectivity", which every run above printed. It
records, without asserting them, the "Found N objects" line, whether
``Shell>`` is reached, "ignoring board type" and "Ignoring probe of rev 1 CA
bus" (no run has reached the attach, so their absence proves nothing yet), the
other lines named above and the last console line. The acceptance,
``Shell>``, was met once, by run 9 by hand; this test does not assert it. Two
more tests, ``test_shell_on_card_text_window`` (``product=x3``, the slot's
default, an R420) and ``test_shell_on_r350_card_text_window`` (``product=x2``),
run with the pipe, fitted by a ``-device`` because the test harness passes
``-vga none``, and assert that the PROM selects it as the kernel's VGA console
and that ``Shell>`` is both on the console and in the card's text buffer
(:ref:`prism-graphics`); the first runs without it.
The test builds the two flash stores with the
``qemu-sgi-machine-init`` tool for the Altix 350's two-module ring, whose
flash layout is the same SHub 1 PROM store. The runs above were made by hand
with the same command; the test itself ran once through ``tools/qtest`` with the image under an asset directory, and
passed its two assertions.
