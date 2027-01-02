.. SPDX-License-Identifier: BSD-3-Clause

.. _prism:

Prism
=====

The Prism is SGI's Itanium 2 visualization system: Altix compute modules on
NUMAlink with an XG2N graphics module, whose two TIO chips each carry a TIOCA
bridge and a graphics board. The ``prism`` machine builds a base module and an
XG2N, cabled as in a real Prism less its third module. The stock SHub 1 PROM
runs to its EFI shell on it and finds both graphics buses, and Linux drives a
card on each (`Model runs`_). One distribution image has been booted on an
earlier form of it, with one TIO: the T2/Linux live ISO of October 2026, kernel 7.3.0-epic1-SN2-GPU,
started by ``tools/origami run linux`` with 4 processors on 2 nodes. It
reached the ``Madison login:`` prompt, and passed the console assertions of
``tools/origami test boot-repeat``, in two Origami runs,
``linux-20261205T105451-c78a07`` and ``linux-20261205T123446-aae6fd``
(in a model run: 34 and about 33 minutes from launch, host load about 150 to
320). A third run, ``linux-20261205T100202-6d3516``, also reached the prompt
but failed those assertions, because one pattern did not allow for the colour
codes inside the welcome banner; the pattern has been fixed since. The image's root
account has an empty password that its PAM refuses, so no command ran in
the guest.

Facts are rated *established*, *observed*, *software expectation*,
*inferred*, *approximation* or *unknown*, as on the other SGI pages. What comes
from the PROM or from Linux's source is a *software expectation*, not a fact
about the hardware. Facts read from one real Prism, below, are *inferred*: its
owner has not published the capture or the dumps. No Prism specification is
held.

Sources
-------

- A real Prism running SAL 5.02 and Linux 7.3.0-epic1-SN2-PRISM, captured on
  2026-11-01: three compute modules of two 1500 MHz processors, one graphics
  brick with two FireGL X3 cards, and two modules with an IO10. The capture has
  the kernel log, ``/proc/sgi_sn/sn_topology``, ``/proc/interrupts`` and
  ``lspci -vvv -xxx``. With it go four register dumps made by SGI's ``errdmp``
  on the same day, which cover the SHubs, the TIOs and the TIOCAs.
- SGI's package statement for snprom 10.54 build 70399 (SAL 5.04) assigns
  the SHub 1 image to the "Prism Rackmount" and "Prism Deskside"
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
  card of the guide (007-4701-003 printed p. 31, *established*). The standard
  IO10, which the real Prism carries (*inferred*: ``10a9:100a``, ``10a9:100f``,
  a VSC7174 SATA controller and a BCM5701), has no model;
- the XG2N graphics module: node 1 (a SHub 1 and two processors, 2 GiB), its
  L1, and two TIOs, ``tio`` and ``tio1``, each with a TIOCA on corelet 2 and a
  graphics slot on the TIOCA's bus. Corelets 0, 1 and 3 hold nothing and read as
  the TIO models them (:ref:`sgi-tio`).

Four NUMAlink cables join them in a ring:

.. list-table::
   :header-rows: 1

   * - Cable
     - From
     - To
     - In the real Prism
   * - ``numalink0``
     - XG2N node NI0
     - base node NI1
     - *inferred*, with the third module between the two
   * - ``tio-link``
     - XG2N node NI1
     - ``tio`` port 1
     - *inferred*: ``001c02`` NI1 to ``001b02#1`` port 1
   * - ``tio-peer``
     - ``tio`` port 0
     - ``tio1`` port 0
     - *inferred*: ``001b02#1`` to ``001b02#2``
   * - ``tio1-link``
     - ``tio1`` port 1
     - base node NI0
     - *inferred*: ``001b02#2`` port 1 to ``001c01`` NI0

The third module, ``001c03``, sits in the first cable: its NI0 joins ``001c01``
NI1 and its NI1 joins ``001c02`` NI0. The model leaves it out because the
two-node build is the smallest the guide prints (below), an *approximation* of a
ring that small. The PROM numbers the nodes 0 and 2 and the TIOs 1 and 3, as on
the real one, and Linux's topology file on the model gives the same bricks,
slabs, NASIDs, cable ends and PCI segments (``0017`` and ``001b``) for these two
modules as the capture does.

The two modules sit in rack 1, bays 1 and 2, and every L1 reports partition 0,
which the machine does not let a launch change: the PROM's reset path with no L2
sends nothing and parks when an L1 reports another partition (*software
expectation*).

The XG2N's L1 opens three links. Link 0 is the node's UART, as on every node.
Links 1 and 2 are the controller word links of ``tio`` and ``tio1`` at
``0x9003_8000``: the machine sets each TIO's ``chardev`` to its link, so a word
the PROM writes there reaches this L1 and the L1's reply comes back through the
TIO (:ref:`sgi-tio`). The link number is the slab the PROM then gives the TIO,
and the real TIOs are slabs 1 and 2 of ``001b02`` (*inferred*) next to the
module's node ``001c02``; that they share the node's L1 is *inferred* from the
shared rack and slot. The TIOs' links report no processor and no memory. A
multi-link L1 starts outside console mode (the L1 model's rule for several
links), so the XG2N's console, the second ``-serial``, prints nothing until it
gets Ctrl-D. With that sent before the start, the PROM on node 1 printed its
version banner, memory tests and NUMAlink discovery there, up to "Waiting for
peers to complete discovery.... DONE", and nothing more by the time node 0
reached ``Shell>``. Without it the line stayed empty (in a model run, one run
each).

The first pipe, the two functions of an ATI R420 card (FireGL X3-256), is fitted
by default on ``tio``'s bus, ``tioca-pci``. The catalogue has two graphics
slots, as the Onyx 4's pipes are slots of its G2 (:ref:`sgi-sn-graphics-pipes`):
``xg2n-pipe`` at ``bus=tioca-pci,addr=0`` and ``xg2n-pipe-1`` at
``bus=tioca1-pci,addr=0``. A real Prism's brick has a card on each (*inferred*).
The second slot is empty by default, since each pipe costs the host a rendering
engine. ``-vga none`` leaves the default pipe out, and any graphics ``-device``
replaces it, so a two-head Prism names both::

    -device ati-r300,bus=tioca-pci,addr=0,product=x3
    -device ati-r300,bus=tioca1-pci,addr=0,product=x3

``product=x2`` is an R350. A pipe takes its slot's facts for what it leaves
unset. What it presents, and the facts the slot gives it, are on
:ref:`prism-graphics`.

The machine refuses:

- any ``l1-type-code`` value but 98, 94 and 108, a value for any module but
  the XG2N (module 1), and the bare ``l1-type-code=108`` (below);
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
is ``madison-1600-3m`` as on the Altix machines (*approximation*: the captured
Prism's run at 1500 MHz).

Each node holds two processors. The guide prints the XG2N's node board with
zero or two processors, and a base module with an XG2N alone as holding at
most 4 processors and 48 GB (007-4701-003 printed p. 32, PDF p. 54). Its Table
3-1 (printed p. 60, PDF p. 82) is the table for Power Systems, the ring
topology, with 4 to 8 processors, so the 4-processor minimum is the Power
System's: Team Systems are Table 3-2. The pages were read directly in the PDF,
and the printed content is *established*. That the XG2N of the smallest build
holds two is *inferred* from those. The captured Prism's graphics brick has two
on its node ``001c02`` (*inferred*). With none, the PROM took a bus error while
it initialized the headless node (`Model runs`_).

The machine builds its wiring itself and reads the catalogue only for its
graphics slots. The catalogue describes it so that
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
nothing (*software expectation*: the stock PROM, :src:`snprom-10.54-shub1`, SAL 5.04, SHA-256
``51ccf9ad830b85ee6c88d6d73d2512322a86454e63db51c57454679283a34617``, whose
request routine is at ``0xffac0420`` as :ref:`sgi-sn2-l1` cites it; chips
``devices/tio/prom-access-shub1.md`` at ``66230170``). A real Prism's TIOs are
``001b02#1`` and ``001b02#2`` in Linux's topology file, whose brick letter comes
from the L1's answer by way of the PROM, so the letter is ``b``, the machine's
default (*inferred*: the ``001b02`` read is the contributor's own, from a Prism
whose topology file is not published). The published sample in the performance
guide (007-4751-001 printed p. 18) prints its pipes as ``(PCI:23:0:0)``,
``(PCI:27:0:0)``, ``(PCI:39:0:0)`` and ``(PCI:43:0:0)``. Reading the first
number as the PROM's segment is an inference, not something the guide says
(*inferred*). On that reading a segment is 16 times the module number plus 5 or
6 for ``l`` and 7 or 11 for ``^`` and ``b``, so the sample rules out ``l`` (it
would give 21, 22, 37 and 38) and does not tell ``^`` from ``b`` (chips
``platforms/sn2/prism-pipe-enumeration.md`` section 1, at ``a6ca3ddd9161``,
*software expectation* for the PROM's numbering). The other two letters stay as
settings because the PROM accepts them. The L1 and L2 guide's brick-type table
has no XG2N (007-3938-004 printed p. 47, *established*), and the ``gfxtopology``
sample (007-4751-001 printed p. 19) names the pipe by its module, ``001c02/1``.

The public 2019 serial boot logs of a Prism list its one pipe at
``0006:00:00.0``: segment 6, bus 0. That is the value for ``l`` on slab 2 of
module 0, and no ``^`` or ``b`` gives 6 (7 and 11 are the nearest). Module 0
means the pipe's TIO is in the first module, a one-node machine and not an XG2N
behind a base module, so the log fits ``l`` on a one-node Deskside, which the
model does not build, and does not speak to the XG2N (*inferred*: the logs name
neither letter nor slab, and the PROM's numbering in that log was not read;
chips ``platforms/sn2/prism-pipe-enumeration.md`` section 1, at
``a6ca3ddd9161``). The two sources describe two shapes of machine and do not
conflict.

``l`` is not the XG2N graphics module's letter (*inferred*), although the PROM
accepts it: that module's L1 answers ``b``. A one-node Deskside most likely
reports ``l`` (*inferred*); the model does not build one.

``l1-type-code`` has the shape of the other slotted settings
(``chassis-eeprom``, ``board-eeprom``: :ref:`sgi-properties`): a list property,
one entry a module, set as ``l1-type-code.0=,l1-type-code.1=108`` (an empty
entry is a gap, as the launcher writes one for the other slotted settings).
Entry 1, the XG2N's, is the L1 type letter as a decimal integer: 108 (``l``),
94 (``^``, which needs no shell quoting as a code) or 98 (``b``). Entries are
decimal only: ``0x6c`` is refused, where the MIPS machines' scalar
``l1-type-code`` is a ``uint8`` that takes ``0x41``. The default is 98. Entry 0
must stay empty and there is no entry 2: the base module's L1 keeps ``O``, the
letter its PIC attach accepts (*software expectation*). Any other value, and a
non-integer, is refused. A test runs all three legal values. The bare
``l1-type-code=108`` is refused.

The name therefore has two shapes across machine types, a known difference and
not a defect. On the MIPS machines ``l1-type-code`` is one scalar for every
node's L1; on the Prism it is a list, one entry a module, because only the
XG2N's L1 takes it. ``query-sgi-machines`` therefore has a definition for each:
``l1-type-code`` and, for the list, ``xg2n-type-code``.

The TIOs' revision is 2, as the real ones' (*inferred*, :ref:`sgi-tio`); it is
also the lowest the PROM attaches a TIOCA for (*software expectation*: below it
the PROM prints "Ignoring probe of rev 1 CA bus").

.. _prism-usb:

The USB card
------------

Keyboard and mouse are USB, on a card in the base module separate from the
IO10. The machine fits one of its functions, ``nec-ohci``
(:ref:`sgi-nec-usb-hcd`), and, unless ``-nodefaults`` is given, a ``usb-kbd``
and a ``usb-tablet`` on it. The tablet is a model choice: its absolute
position needs no pointer grab in a viewer.

.. list-table::
   :header-rows: 1
   :widths: 40 14 46

   * - Fact
     - Rating
     - Basis
   * - A four-port USB card, preferably in PCI bus 2 slot 2, the base module's
       top slot
     - *established*
     - 007-4701-002 printed p. 16; 007-4701-003 printed p. 31 (the card is
       factory-installed in the top slot). Some configurations use another slot.
   * - Three functions at device 2 of bus 02: ``1033:0035`` twice (revision
       ``0x41``) and ``1033:00e0`` (revision ``0x02``), with a keyboard on the
       first OHCI function and a mouse on the second
     - *observed*
     - A six-pipe Prism's owner published its Linux 2.4 boot messages and
       ``lspci`` output as `prism-linux.txt
       <https://www.okqubit.net/machines/hinv/prism-linux.txt>`__ (SHA-256
       ``66988923935b2b4acda443baae541e922ad9ec91981574aba302bdf9e4c7ff30``),
       linked from the Prism entry of https://www.okqubit.net/machines/sgi.html.
       The server dates the file 2016-11-25; the capture's own date is not
       stated. At :src:`okqubit-prism-linux lines 137-139` it lists
       ``02:02.0`` and ``.1`` as ``1033:0035`` (rev 41) and ``02:02.2`` as
       ``1033:00e0`` (rev 02). At
       :src:`okqubit-prism-linux lines 383-404` the keyboard is on
       ``02:02.0``'s bus and the mouse on ``02:02.1``'s. Linux's bus 02 is
       taken to be the guide's bus 2, *inferred*.
   * - Bus 2 is the PIC's second head
     - *inferred*
     - The IO10 is on bus 1 in the same listing, and the model's first head.
   * - The chip is a NEC uPD720101
     - *inferred*
     - The IDs fit that chip and others of NEC's; no source prints the part.
   * - One OHCI function with all four ports, no second OHCI or EHCI
     - *approximation*
     - Enough for a keyboard and pointer. A guest sees one controller where
       the card has three functions. It reports the observed revision
       ``0x41``.
   * - Subsystem IDs and SGI part number
     - *unknown*
     - No source held.
   * - Debian 7's Linux 3.14 stops enumerating the keyboard and tablet: its
       hub thread blocks after the first control transfers
     - *inferred*
     - In a model run the guest enabled the OHCI's start-of-frame interrupt
       inside the handler for the card's interrupt, and the next frame set
       that bit before the handler cleared the done-queue bit. The line,
       high since the interrupt that started the handler, never fell, so
       the PIC, which sends a packet only when an input rises, sent no
       second one and the guest never looked at the controller again. The
       handler took 3.7 to 8.1 ms of guest clock between that enable and its
       last register write, against 1 ms frames. The PIC rule is the Bridge
       (rev 4.0 section 11.2) and XBridge (rev 0.5 section 10.2) rule,
       *inferred* for the PIC, which has no specification held. SGI's own
       kernels force the input again after every interrupt with a
       force-with-pin write (``sn_end_irq`` in ``arch/ia64/sn/kernel/irq.c``
       of Linux 2.6.33-rc5, on unless ``sn_force_interrupt_flag`` is
       cleared), a *software expectation* that rearms exactly this case. Linux
       3.14 has no such hook and checks for lost interrupts on the SHub 1
       only (``is_shub1()`` in ``arch/ia64/sn/kernel/sn2/timer_interrupt.c``),
       so a real card may lose the same race, with a window the real
       processor makes far shorter. No capture of a real Prism running that
       kernel is held, and a 2.6.2x or 2.6.32 era ia64 kernel on the model
       has not been tried. The T2 kernel above is not affected.

In one model run each, on the stock SHub 1 PROM image, the PROM placed BAR 0
and wrote interrupt line 63, and its EFI shell loaded its OHCI, USB bus and
USB keyboard drivers and ran a command typed with ``sendkey``. Its USB mouse
driver bound nothing. The T2 Linux live ISO, started with ``init=/bin/bash``
with ``ohci-pci`` and ``usbhid`` loaded, listed both devices and read a key,
an absolute position and a button from their event devices. These show what
the model and this software do, not what the card does. The IOC4 model also
has PS/2 devices, and its mouse stays QEMU's current pointer until the guest
polls the tablet (in a model run).

Out of scope
------------

The third and later compute modules, the Deskside, the Team topology, the
ImageSync and USB cards, and the standard IO10 card have no model. The only disk
path is the base module's IO9 ISP12160, as on the Altix 350.

Model runs
----------

All runs are of the stock ``shub1snprom.bin`` (SAL 5.04) from reset with
``-smp 4`` and ``-m 4096``. With the two TIOs the PROM prints::

    Found 4 objects (2 chipsets, 0 routers, 2 iochipsets) in 82955 usec
    4 CPUs on 4 nodes found.

lists a ``GAbrick`` bus for ``slab1:corelet2:agp`` at ``0x0017`` and for
``slab2:corelet2:agp`` at ``0x001b``, selects the first bus's card as the
kernel's VGA console (``[0017:00:00.00]``) and reaches ``Shell>`` after about 36
seconds. A Linux 7.3.0-epic1-SN2 kernel with radeon then ran on it with an R420
on each bus: both cards came up in AGP mode at 8x with a framebuffer console
each, 294 seconds into the run. Its topology file matches the real Prism's as
said above, and the first bridge's registers ended at the real one's values
(:ref:`sgi-tioca`).

What the PROM needs from the TIOs was found by letting it run until it stopped,
each time on a machine that answered one thing more:

- The lock pair at ``0x901d_0180``: with no answer the PROM gives the TIO up
  ("cache_advert: timed out locking") and counts no iochipset.
- The link credit words, the L1 status word and the L1 word link: without them
  the PROM stops in discovery.
- An L1 that answers on the TIO's link, including the PROM's version report
  ``0x100b`` (*software expectation*).
- Two processors on the XG2N's node: with none the PROM prints "Initializing
  headless node" and takes a bus error on a store. Why is *unknown*.
- An answer of 0 from a corelet with nothing on it, and storage in the ports'
  reset-enable words, for the I/O discovery and the partition fences.
- The arrival port in bit 56 of a vector read of the TIO's identity
  (:ref:`sgi-tio`): with two TIOs and that bit always 0, the PROM takes a bus
  error in its walk of the ring and restarts.
- A TIO clock that counts: otherwise the PROM prints "clock is bad" for that
  TIO's slab and goes on.

The PROM's I/O set-up also makes a few dozen accesses to the PIC's widget
registers that the PIC model refuses and logs, before ``Shell>``.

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

T2/Linux and the debug build
----------------------------

The T2/Linux live ISO (``t2-sn2-prism-oct26.iso``, kernel 7.3.6, systemd 262)
reaches ``Madison login:`` on an optimised build, and on a build with
``debug_tcg`` it can stop before the login with systemd's ``Failed to fork off
sandboxing environment for executing generators: Protocol error`` and then
``Freezing execution`` (in model runs; ``tools/origami build qemu`` builds with
``debug_tcg`` unless given ``--no-debug``). It is a speed limit and not a model
fault. Both builds run the same model code. systemd gives its generators 30 s
(an ``alarm(30)``, read from systemd's source on GitHub, not from the 262
tarball), and the emulated generators took 32 to 39 s from the machine-id line on
the debug build and 24 to 33 s on the optimised one. Twelve starts of one trunk
commit, host load 154 to 385: the debug build stopped in 5 of 6, the optimised
build in 0 of 6 (p = 0.015); an earlier set had 17 of 23 and 0 of 17 (evidence
``ia64-prism-t2-freeze-2026-12-30``). On trunk ``afd68798088a``, an optimised
build reached ``Madison login:`` in 6 of 6 starts, nothing typed, 1952 to 2098 s
after launch on a first boot of the ISO (host load 110 to 238), with the
generators done 20 to 24 s after the machine-id line and no ``Freezing
execution`` (evidence ``ia64-prism-t2-login-2026-12-30``). Each of those runs
printed ``FAILED`` for the journal, udev, hwdb-update and polkit units, whose
timeouts systemd recovered from; they were not examined.

That the alarm killed the generators is *established* from the guest's own log: a
run with systemd debug logging on an optimised build printed ``(sd-gens)`` forking
``(generators)`` at 256.8 s and ``'(generators)' terminated by signal ALRM`` at
286.9 s, then the ``Protocol error`` and ``Freezing execution`` lines. In systemd
262 that error only means the child exited non-zero; no ``clone``, ``unshare`` or
``socketpair`` call failed. All three freezes of the unmodified binary show the
ALRM line. The generators are slow because of cold reads: one 8.5 MB library took
11.6 s, of which 11.3 s was guest kernel CPU, mostly decompression, while the CD
itself reads at 13 MB/s. The guest's squashfs module has one decompressor
(*inferred* from the module's strings), so the four CPUs queue for it. With the
libraries read before systemd starts, the window fell to 5.5 to 11.0 s in 4 of 4
runs. Under ``-icount shift=0,sleep=off`` it was 1.9 to 3.0 s in 3 of 3 runs, and
one such run on the untouched ISO reached ``Madison login:`` after about 1 h 37 min.

Counts on the optimised build, from ISO copies with systemd debug logging and host
load 97 to 369: 3 of 30 starts froze, with generator windows of 18 to 29.5 s on the
passes. Skipping the ALAT replay when the table is empty sped up one cold read but
left the freezes at 4 of 19, so it is not a fix. The rate on the unmodified ISO is
not measured. One of two starts in the sweep of 2026-12-31 and one of three on
trunk ``71d359776c3c`` (evidence ``ia64-sweep-new-trunk-2027-01-01``) froze the same
way; the rest reached ``Madison login:``. The Debian 7 Prism file passed in both.
Nothing was typed at the login prompt, and the optimised runs did not check the
guest after it. The timer, protection-key and TLB paths were not traced, because
the warm-cache result leaves them nothing to explain. A run that must pass every
time needs a longer generator timeout inside the ISO's systemd, or the libraries
read first, which is not a QEMU change. Evidence: ``ia64-prism-t2-freeze-2027-01-01``.

.. _prism-functional:

Functional test
---------------

``test_prism_prom.py`` (thorough) takes the SHub 1 image from the
``firmware/snprom-10.54`` directory of ``$QEMU_TEST_SGI_ASSET_DIR``, or from the
file ``PRISM_PROM`` names, and skips, naming the path it looked at, when
neither exists. It runs the PROM from reset on the machine and logs how it stopped
(the last console and log lines) before it asserts anything. With no pipe it
asserts the SAL banner, the start of "Discovering NUMAlink connectivity" and,
when the PROM prints its count, four objects: two chipsets and two iochipsets.
Three more tests fit pipes, each by a ``-device`` because the test harness passes
``-vga none``: ``test_shell_on_card_text_window`` (``product=x3``, the slot's
default, an R420), ``test_shell_on_r350_card_text_window`` (``product=x2``) and
``test_shell_with_two_pipes`` (an R420 on each TIO). They assert that the PROM
lists both graphics buses and picks the first bus's card as the VGA
console, and that ``Shell>`` is both on the console and in that card's text
buffer (:ref:`prism-graphics`).
All four pass with the PROM of SAL 5.04 and with that of 4.56, which words the
VGA console line differently. The test builds the two flash stores with the
``qemu-sgi-machine-init`` tool for the Altix 350's two-module ring, whose
flash layout is the same SHub 1 PROM store.
