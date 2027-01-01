.. SPDX-License-Identifier: BSD-3-Clause

.. _altix450:

Altix 450
=========

The Altix 450 is the small SHub 2 Altix: the Altix 4700's blades (:ref:`altix4700`)
in a 5U individual rack unit (IRU) of five slots. The ``altix450`` machine builds
one full IRU: a base I/O blade and up to four compute blades. The stock SHub 2
PROM (SAL 1.54) runs on it from reset to the EFI shell with one to four compute
blades (in model runs).

The machine
-----------

``-machine altix450,nodes=N`` with N from 1 to 4, 4 by default, takes exactly
``-smp`` 2N and ``-m`` 2N GiB, two processors and 2 GiB to a compute blade::

  qemu-system-ia64 -M altix450 -m 8G -bios shub2snprom.bin \
    -display none -serial stdio

Everything else is the ``altix4700`` machine's, whose code builds both: the
refusals, the base I/O blade with its SAS controller and optional network card,
the L1 answers and their ratings. ``-bios`` fills the flash of every compute
blade. The processor is the one exception: the 450 takes only
``madison-1600-3m``, and ``processor=montecito-9050`` is refused with
``altix450 takes no processor 'montecito-9050'`` (``tests/qtest/sgi-altix4700-test.c``).

The machine's small choices are in the table below. Each row has the rating the
page gives it, or the 4700 page when this page points there. A row marked "not
rated" has none on either page.

.. list-table::
   :header-rows: 1
   :widths: 26 14 60

   * - Choice
     - Rating
     - Basis
   * - The processor is ``madison-1600-3m`` at 1.6 GHz, and it is the only one
       the 450 takes
     - *approximation*
     - The 4700 entry's rating (:ref:`the 4700 table <altix4700-montecito>`).
       The catalogue lists no other processor for the 450, so the 4700's
       ``montecito-9050`` and ``montvale-9140n`` are refused.
   * - Each compute blade has 2 GiB
     - *approximation*
     - The 4700 entry's rating for the memory (:ref:`the 4700 table
       <altix4700-montecito>`).
   * - One to four compute blades of two processors each, four by default
     - not rated
     - Four come first in the catalogue because the machine has four when
       nothing is asked. The Altix 450 guide allows up to four single-wide blades and
       one double-wide blade in an IRU and gives no fixed count, so how many
       compute blades a real system has is not settled.
   * - The base I/O blade is in slot 0 and compute blade N in slot N + 1
     - *inferred*
     - The PROM accepts a base I/O blade in any slot, so the layout runs the
       PROM whichever slot it takes (*inferred*: no code was found that needs
       a given slot). The datasheet's "slot 1" for that blade probably counts
       from 1, which is slot 0 here (*inferred*). The slots themselves, 0 to
       4, are as the model has them (*established*). See `The enclosure`_.
   * - A blade's NI0 goes to the left router and its NI1 to the right one
     - *inferred*
     - The link lists of SGI's diagnostic scan test (`The enclosure`_).
   * - Rack 1 and bay 1, and one L1 for each chip
     - *approximation*
     - See `The enclosure`_.
   * - Each compute blade's console is its own serial port, in slot order
     - not rated
     - The PROM's first blade, in slot 1, has the EFI console. The order a
       real IRU numbers its consoles in is not settled.

The enclosure
-------------

- That the IRU has five blade slots and two built-in NUMAlink 4 routers, and
  needs at least one base I/O blade, is *established* by the Altix 450 System
  User's Guide (007-4857-002). That the slots are numbered 0 to 4 is
  *established* by the same guide's earlier edition (007-4857-001 p. 64,
  Figure 3-3).
- The wiring is *inferred*, from the link lists of SGI's diagnostic scan test
  (``platforms/sn2/altix-450.md``, "The scan link lists"): a blade's NI0 goes
  to the left router and its NI1 to the right one, from slot 0 up on
  connectors F, E, D, C and B of the left router and
  B, C, D, E and F of the right. No link joins the two routers. The guide's block
  diagram (printed p. 71, Figure 3-4) draws a router on each side of the five
  slots with ports A to H, and chips reads the same connector order from it
  (*established* as drawn: ``platforms/sn2/altix-450.md`` section 2 at
  ``87bcf9ec7``). The order was not checked against the drawing for this page:
  the extracted text of the figure carries the port labels, not which slot each
  joins.
- That scan test offers the same base I/O blades as on the 4700, in slot 0 only
  (the datasheet differs, in the next item), and the same IP73, IP75 and IP81
  compute boards (*software expectation*). The machine's L1 gives board type
  ``0x200``, as the ``altix4700``'s does.
- The model puts the base I/O blade in slot 0 and compute blade N in slot
  N + 1, *inferred* from the PROM's handling of slots (chips
  ``platforms/sn2/altix-450.md``, section "Blade slots in the PROM", at
  ``e3ed10626a57``). The SGI Altix 450 product datasheet (J15167, 2007) says
  the double-width base I/O blade is for blade slot 1 only (*established* as a
  datasheet statement). It probably counts positions from 1, so its slot 1 is
  slot 0 here (*inferred*). The PROM takes a node's slot from the L1 request
  ``0x0013``, first integer, where 255 means none (*established* as code), and
  a peer's or TIO's slot from bits 38:35 of its ``SCRATCH2`` word (*established*
  as code). Each blade must give the same slot in both places, and distinct
  blades distinct slots, or nodes with the same rack, bay, slot and slab merge
  (chips gives this without a rating). The model gives both from the same slot
  number: a compute blade's SHub 2 returns the word with the slot at
  ``0x1003_8200``, where the PROM reads a SHub's (chips
  ``devices/shub/shub2-numalink-neighbour.md``), and the TIO's ``SCRATCH2``
  resets to it. Only a SHub node can become the global master (*established*
  as code), so the base I/O blade, a TIO, never does, and the compute blade in
  the lowest slot becomes NASID 0 (*inferred*). The console is the system controller UART and does not need the
  base I/O blade (*inferred*). What sets ``SCRATCH6`` bit 3, the second
  global-master preference, is *unknown*, and the model leaves it 0.
- Rack 1 and bay 1, and one L1 for each chip, are an *approximation*.

Each compute blade's console is its own serial port: ``-serial`` options go to
the blades in slot order. The PROM's first blade, in slot 1, has the EFI console.

.. _altix450-catalogue:

Altix 450 catalogue entry
-------------------------

The machine ``altix450`` is built from one topology, ``altix450-iru``: the IRU
with 4, 1, 2 or 3 compute blades. Four come first because the machine has four
when nothing is asked for.

- The entry gives each compute blade a SHub 2 node, two processors and 2 GiB, and
  cables its NI0 and NI1 to the two routers as `The enclosure`_ says. The wiring
  is a *software expectation*, so every size is rated *inferred*.
- The build record leaves out the base I/O blade in slot 0, as the
  :ref:`altix4700` entry does.
- The board name, the router's part and revision, the processor, the memory, the
  PROM, the disk bus and the network card are the 4700 entry's, with its ratings
  (:ref:`altix4700-catalogue`).
- The record has one L1 for the IRU. The machine gives each compute blade an L1
  with a console of its own, so a size lists one serial line for each blade: the
  first is the PROM's console, the rest are the other blades'.

Several SHub 2 nodes
--------------------

The PROM numbers the compute blades NASID 0, 2, 4 and 6 and the base I/O blade 1.
It needed three things of the model beyond the one-node 4700: a peer's registers
and memory over the routers, NASID 0's window from other nodes, and a clock that
follows the first node's (:ref:`sgi-shub2`). It then prints ``8 CPUs on 5 nodes
found.`` and lists 8 processors and 8 GiB enabled and none disabled.

It also prints ``clock is bad`` for the base I/O blade, on one node too. No log of
a real machine that is held shows that line; nothing was seen to depend on it.

Linux
-----

A Debian 7 disk (its own 3.14 kernel, booted at the shell with ``fs0:``,
``cd EFI\BOOT`` and ``BOOTIA64.EFI``) reached ``altix login:`` with one blade,
2 CPUs on 2 nodes, in 2 of 2 starts on a debug build (199 and 247 s from PROM
start) and in 1 of 1 on an optimised build of trunk (175 s), and with four
blades, 8 CPUs, in 1 of 1 on the debug build (246 s) (in model runs; no Return
needed, and the debug runs' consoles hold no panic, ``BUG``, call trace, soft
lockup or machine check; ``ia64-altix450-check-2026-12-30``,
``ia64-landed-trunk-sweep-2026-12-31``). A ``reboot`` at the login of the
one-blade runs ran the PROM, the shell lines and the kernel again and came back
to the login (243 and 192 s), and a file written before it read back. Not run:
two or three blades, a reboot with four blades, typing at the login of the
optimised build.

T2/Linux with kernel 7.3.6 (``7.3.6-t2-epic1``) booted on four compute blades
from a SAS disk to a login on ``ttySG0`` in 237 s, with the disk and the network
card fitted as on the :ref:`altix4700` (in one model run). It brought up 8
processors on 4 memory nodes of 2 GiB, at distance 22 from one another.
``/proc/sgi_sn/sn_topology`` names each blade, router and link of the enclosure
as wired above. The processors took interrupts on every node, and
``/proc/sgi_sn/ptc_statistics`` counted 5694 global TLB purges and no deadlock;
a purge in the model completes at once, so none can occur.

Tests
-----

``tests/qtest/sgi-altix4700-test.c`` checks the enclosure's parts, each blade's
identity word, the remote windows and memory of four nodes, a second node on
NASID 0, the slave clocks and the refusals. The functional test
``test_altix450_prom.py`` (thorough, skipped without ``ALTIX4700_PROM``) runs
the PROM on four compute blades to ``Shell>``. A skipped functional test is not a
pass.

Not modelled
------------

- More than one IRU: the routers' connectors G and H lead out of the enclosure
  and have no cable.
- Dual-core processors and two-socket blades: a node has two Madisons, each one
  core. The Montecito-class types of the :ref:`altix4700` are not offered here.
- The enclosure's own L1 controller, and the PCI Express blades.
