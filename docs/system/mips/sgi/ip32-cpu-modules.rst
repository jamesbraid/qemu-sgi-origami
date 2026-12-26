.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-ip32-cpu-modules:

================================================================
IP32 processor modules: choices, identity words and open items
================================================================

Used in :ref:`sgi-ip32` (the ``o2`` and ``o2plus`` machines).

.. seealso::

   Platform page: :ref:`sgi-ip32`, in particular :ref:`sgi-ip32-processor`,
   :ref:`sgi-ip32-r5000` and :ref:`sgi-ip32-o2plus`. Related parts:
   :doc:`hardware/r10000`, :doc:`hardware/crime`.

SGI sold the O2 and O2+ with six processors: the R5000, the RM5271
(marketed as the RM5200), the RM7000A, the R10000, the R12000 and the R12000A.
This page records, for each, what real machines print for the identity words
and cache sizes, what clock and strap reading the evidence supports, what the
model fits and what is not known. The machines the model builds and the
options that select a module are on :ref:`sgi-ip32`. Facts carry the ratings
in :ref:`sgi-ratings`.

No raw Config word and no strap word from a running O2 module of any kind is
held. Every Config field and strap code below is a reading from a printed size
or a driver formula, not a read, so none is *observed*. A statement made by one
owner or one reseller is *unknown*, not *observed*, unless it is a pasted
listing or boot print. A part number taken from listings is at most *inferred*,
from two or more independent ones; only a photographed label or a printed
``hinv`` or FRU line would make it *observed*.

.. _sgi-ip32-cpu-modules-sources:

Sources
=======

The module readings come from the reverse-engineering notes of the chips
repository at commit ``d121ef28``: ``devices/rm5271/README.md``,
``devices/rm7000a/README.md``, ``platforms/ip32/cpu-modules.md`` and the
R12000 section of ``devices/r10000_identity/README.md``. The RM7000 family
manual's Config fields come from ``devices/rm7000a/README.md`` at
``2968f71f4f19``. They cite the following, which this page cites through them.

- QED, *RM5271 Microprocessor with External Cache Interface*, revision 1.3
  (February 2000), RM5271-DS0012000001, and PMC-Sierra, *RM7000A
  Microprocessor with On-chip Secondary Cache Data Sheet*, PMC-2002227
  issue 5 (August 2002).
- NEC *VR10000 Series User's Manual*, fourth edition,
  :src:`nec-vr10000-series-um-4`, appendices B and C for the R12000 and
  R12000A.
- *CRIME 1.5 Specification*, :src:`sgi-crime-1.5-spec`.
- SGI upgrade instructions 007-3998-003 and 007-4323-001 and the O2+ data
  sheets, forms 3104 and 3104a.
- Andrej Bukosek's O2 hardware collection page, its "Processor options" table,
  :src:`bukosek-sgi-o2`. It gives part families, not suffixes, and cites no
  source for the table.
- The 4dwm.com part-number catalogue, index text only (no part page is held),
  for ``030-0993-001``, ``030-0994-001``, ``030-1493-001``, ``030-1529-003``,
  ``030-1529-004`` and ``030-1733-002``.
- Published ``hinv`` listings and boot prints, cited by newsgroup or list and
  message identifier, and a NetBSD boot of an O2 with an R12000,
  :src:`dmesgd-5290`.
- Public drivers at Linux ``db2ddb871435``, OpenBSD ``2df91d80c104`` and NetBSD
  ``07004b2a9dac``, as *software expectation* only.
- An owner's article on fitting a 600 MHz part to a 300 MHz module, text dated
  16 November 2003, cited as "the 600 MHz article". It is third-party: it may
  confirm a fact and never supplies one.

.. _sgi-ip32-cpu-modules-table:

The modules and the model
=========================

.. list-table::
   :header-rows: 1

   * - Module
     - Printed identity
     - Model fits it
     - Value the model reports
   * - R5000, 200 MHz, 1 MiB
     - see :ref:`sgi-ip32-r5000`
     - ``o2``, ``processor=r5000-200mhz-1mb``, with EC and EP set to 0 by ``o2.c`` (the R5000 has no
       reset word), approximations
     - PRId ``0x00002321``, FCR0 ``0x00002310``: a model selection,
       *approximation*
   * - RM5271, 300 MHz, 1 MiB
       (:ref:`details <sgi-ip32-cpu-modules-rm5271>`)
     - implementation ``0x28``, revision 10.0
     - ``o2`` and ``o2plus``, ``processor=rm5271-300mhz-1mb``, with EC 1 and
       EP 0 set by ``o2.c``, approximations
       (:ref:`sgi-ip32-cpu-modules-rm5271-model`)
     - PRId ``0x000028a0``, FCR0 ``0x000028a0`` from the definition:
       *approximation*
   * - RM7000A, 350 MHz, 256 KiB and 1 MiB
       (:ref:`details <sgi-ip32-cpu-modules-rm7000a>`)
     - ``RM7000`` revision 3.3, FPU revision 2.0
     - ``o2`` and ``o2plus``, ``processor=rm7000a-350mhz-1mb``, with EP 0,
       SE 0, TE 0 and SI 1 set by ``o2.c``, approximations
       (:ref:`sgi-ip32-cpu-modules-rm7000a-model`)
     - PRId ``0x00002733``, FCR0 ``0x00002720``: a model selection,
       *approximation*
   * - R10000, 195 MHz, 1 MiB
     - see :ref:`sgi-ip32-processor`
     - ``o2``, the default
     - QEMU's R10000 identity, revision 2.6: *approximation*
   * - R12000, 270 and 300 MHz, 1 MiB
       (:ref:`details <sgi-ip32-cpu-modules-r12000>`)
     - ``R12000`` revision 2.3
     - ``o2`` and ``o2plus``, ``processor=r12000-270mhz-1mb`` and
       ``r12000-300mhz-1mb``, with DSD set and the 270 MHz module's
       SysClkDiv code 5 fixed in the reset words
     - PRId ``0x00000e23``, FCR0 ``0x00000900``, reset words
       ``0x01118a03`` (270 MHz) and ``0x01118a03`` (300 MHz): each an
       *approximation*
   * - R12000A, 400 MHz, 2 MiB
       (:ref:`details <sgi-ip32-cpu-modules-r12000a>`)
     - ``R12000`` revision 3.5
     - ``o2`` and ``o2plus``, with an R12000 identity and no A mode
     - PRId ``0x00000e35``, FCR0 ``0x00000900``, reset word ``0x011a8e03``:
       each an *approximation*

.. _sgi-ip32-cpu-modules-clock:

The 66.67 MHz clock is CRIME's
==============================

CRIME 1.5 gives 66.67 MHz as one of CRIME's two clock inputs, the clock of its
memory, rendering and I/O side (:src:`sgi-crime-1.5-spec section 2.2.2, p. 2-8`),
*established*. It lists a separate processor bus clock for each processor speed
in Table 5-2 (:src:`sgi-crime-1.5-spec Table 5-2, p. 5-12`): 87.5 MHz at
175 MHz, 97.5 at 195, 90 at 225, 100 at 250, 100 at 300 and 100 at 400,
*established* for what the table states (a design table of 1997, not a
measurement of a shipped module; :re:`chips
platforms/ip32/cpu-modules.md#sysclock-divisors-against-the-6667-mhz-o2-clock
@54384fb55f09; established; spec page`). So 66.67 MHz is CRIME's own 1X clock and the
CRIME timer rate. No source shows it as the SysClock of the RM5271, RM7000A or
R12000 modules.

Read as SysClock, it would need a 4.5 multiplier for a 300 MHz RM5271, a
multiplier of 5.25 (not listed) for a 350 MHz RM7000A and no legal divisor for
a 270 MHz R12000. None of those has a source. The readings the evidence supports are in
the module tables below. The R12000 readings are *inferred*; the RM5271 and
RM7000A SysClock is *unknown*. A model must not derive a multiplier from
66.67 MHz.

.. _sgi-ip32-cpu-modules-rm5271:

RM5271, 300 MHz
===============

.. list-table::
   :header-rows: 1

   * - Fact
     - Rating
     - Basis
   * - SGI part ``030-1493-001``, "300MHZ O2 CPU MODULE, RM5200"
     - *inferred*
     - four listings: an owner's post (with a trailing "C"), a reseller stock
       list, a second reseller post and the 4dwm part index
   * - PRId implementation ``0x28``: an O2 with an old :term:`PROM` prints
       ``Not supported CPU type. PRid<impl>=0x28`` with the module fitted
     - *observed*
     - linux-mips list ``46D3ABA1.4070907@gentoo.org``; :re:`chips devices/rm5271/README.md#identity @54384fb55f09; observed;
       measurement`
   * - IRIX ``hinv`` prints ``MIPS R5000 ... Revision: 10.0`` for CPU and FPU,
       OpenBSD prints ``PMC-Sierra RM52X0 CPU rev 10.0 300 MHz with RM52X0 FPC
       rev 10.0``
     - *observed*
     - a dozen listings from 1999 to 2004, among them ``hinv`` posted
       2001-02-01 (``3A79BB3B.56D9904E@NOSPAMhome.com``); OpenBSD porting log
       part 4; :re:`chips devices/rm5271/README.md#identity @22e43524de3e; observed;
       measurement`
   * - IRIX names the part R5000 because its kernel rewrites implementation
       ``0x28`` to ``0x23`` in the copy it keeps and prints
     - *software expectation*
     - a reading of the shipped IP32 kernel recorded in the reverse-engineering
       notes (:re:`chips devices/rm5271/README.md#identity @54384fb55f09; software
       expectation; software`); no firmware registry entry or image address is cited here
   * - raw PRId ``0x000028a0`` and FCR0 ``0x000028a0``; bits 31:16 not printed
     - *inferred*
     - the prints above: revision 10.0 is the byte ``0xa0``, and both
       implementation bytes are ``0x28`` (:re:`chips devices/rm5271/README.md#identity @54384fb55f09; inferred;
       measurement`). Bits 31:16 are *unknown*
   * - L1 32 KB instruction and 32 KB data, two-way, 32-byte lines
     - *observed* for the sizes, *established* for the part
     - ``hinv`` (:re:`chips devices/rm5271/README.md#caches-and-tlb @54384fb55f09; observed;
       measurement`); the data sheet (:re:`chips devices/rm5271/README.md#caches-and-tlb @54384fb55f09;
       established; spec page`)
   * - L2 1 MB external, direct mapped, block write-through
     - *observed*
     - ``hinv`` in at least a dozen posts; O2+ data sheet 3104a. The data
       sheet's own list (512 KB or 2 MB in the text, 1 MB in Table 3) is
       settled for the module by this (:re:`chips devices/rm5271/README.md#caches-and-tlb @54384fb55f09; observed;
       measurement`)
   * - TLB 48 pairs
     - *established*
     - the data sheet (:re:`chips devices/rm5271/README.md#caches-and-tlb @54384fb55f09;
       established; spec page`)
   * - Config IC 3, DC 3, SC 0, SS 1 (1 MB)
     - *inferred*
     - the kernel's size formulas applied to the printed sizes (:re:`chips devices/rm5271/README.md#config-fields @54384fb55f09; inferred;
       software`). EC, EP,
       SE, K0 and every other field are *unknown*
   * - Multiplier 3 (100 MHz SysClock): strap bits 7:5 = ``001`` and bit 20 = 0
     - *approximation*: the model's choice. The module's SysClock is *unknown*
     - only the 600 MHz article reports 100 MHz, by division, and it supplies
       no fact here. No strap word has been printed
   * - MAD, MADU, three-operand MUL and WAIT exist
     - *established*
     - the data sheet (:re:`chips devices/rm5271/README.md#instruction-set-and-fpu @54384fb55f09;
       established; spec page`)
   * - Cause bit 23 is the dedicated interrupt vector enable
     - *software expectation*
     - Linux (:re:`chips platforms/ip32/cpu-modules.md#cause-vector-bit @54384fb55f09;
       software expectation; software`). The data sheet gives no position
   * - Count runs at half the pipeline clock
     - *software expectation*
     - Linux, NetBSD and the IP32 kernel (:re:`chips devices/rm5271/README.md#interrupts-timer-and-reset
       @54384fb55f09; software expectation; software`)

.. _sgi-ip32-cpu-modules-rm5271-model:

The RM5271 CPU definition
-------------------------

``-cpu RM5271`` is the R5000 model with the changes below. It needs
``x-r5000-ec`` and ``x-r5000-ep`` as the R5000 does; ``o2.c`` sets them to 1
and 0 when ``-cpu`` leaves them unset. The test column names cases in
``tests/qtest/r5000-cpu-test.c`` under ``/rm5271/``.

.. list-table::
   :header-rows: 1

   * - Model behaviour
     - Rating
     - Test
   * - PRId ``0x000028a0`` and FCR0 ``0x000028a0``, bits 31:16 zero
     - *approximation*: the words are *inferred* from the prints above
     - ``reset``, ``cache-identity``
   * - Config reset image as the R5000's: IC 3, DC 3, IB and DB 1, SS 1
       (1 MiB), SC 0. EC and EP are required inputs, and only SE (bit 12)
       and K0 are writable
     - *approximation*: no source gives the module's EC, EP or writable bits
     - ``missing-invalid-modes``, ``legal-modes``, ``immutable-modes``,
       ``config``
   * - TLB 48 even and odd pairs
     - *established*
     - ``tlb``
   * - MAD and MADU add the 64-bit product to HI and LO. They are SPECIAL2
       functions 0 and 1 with rd and sa zero, so MSUB, MSUBU, CLZ and CLO stay
       Reserved Instruction, as on the R5000
     - the instructions are *established*, their encoding *inferred*: GNU
       binutils ``mips-opc.c`` lists ``mad`` and ``madu`` for the R4650 family
       only (flag ``P3``), and the data sheet gives the names without
       encodings
     - ``multiply``, ``user-multiply`` (user mode), ``reserved-0`` to
       ``reserved-3``, ``/r5000/reserved-4`` and ``/r5000/reserved-5``
   * - three-operand MUL writes the low word, sign-extended, to rd and leaves
       HI and LO alone
     - *established*
     - ``multiply``
   * - WAIT stops the CPU until an interrupt is pending. With IE set, EXL
       and ERL clear and the line's IM bit set, the interrupt is taken. With
       IE clear and the IM bit set, the CPU resumes at the next instruction
       and takes nothing, so a guest can idle with interrupts off. A line
       whose IM bit is clear leaves it halted
     - *established* for WAIT and that an interrupt ends it (the data sheet
       says WAIT enables interrupts and lists the pins and the timer as
       exits, pages 11 and 12). The wake with IE clear is *inferred* from
       that text and is a *software expectation* of OpenBSD, whose
       ``cpu_idle_cycle_rm7k`` clears IE before WAIT and is selected for the
       R4600, R4700, R5000, RM52X0 and RM7000 (``sys/arch/mips64/mips64/cpu.c``
       line 400; its errata comment in ``context.S`` groups the R5000 with
       the RM52xx and RM7xxx). That the CPU resumes without taking the
       interrupt is *inferred*: the data sheet's "enables interrupts" could
       also mean the exception is taken. Honouring IM is an *approximation*:
       the data sheet does not say whether a masked line also ends standby
     - ``wait``, ``wait-ie-clear``, ``wait-im-clear``
   * - Status bits 24 and 23 (cache locking) and Cause bit 23 (dedicated
       vector) read zero and have no effect. A write that sets one logs an
       unimplemented-access line. The interrupt vector stays at offset
       ``0x180``
     - *approximation*: the bit positions are *software expectation*
     - ``unmodelled-bits``, ``status``
   * - Count at half the pipeline clock
     - *software expectation*
     - ``count-divider``
   * - CACHE operations complete without effect and Index Load Tag returns
       no stored tag
     - *approximation*
     - ``cache-ops``, ``cache-tag`` (Index Store Tag then Index Load Tag on
       the instruction, data and secondary caches returns no stored tag:
       TagLo reads zero)
   * - Primary and secondary caches are coherent RAM: a cached store is seen
       by an uncached read at once, as a write-back cache would not allow
     - *approximation*
     - ``coherent-ram``
   * - WatchLo and WatchHi accept writes and raise no exception
     - *approximation*: the data sheet does not say whether they exist
     - ``watch``
   * - a migration stream is accepted only between RM5271 models with equal
       EC and EP, never to or from an R5000
     - model rule, no hardware counterpart
     - ``migration``, ``migration-mode-mismatch``, ``migration-to-r5000``,
       ``/r5000/migration-to-rm5271``

The R5000 definition shares the MUL and WAIT implementation, so both execute on
the R5000 model too and are not RM5271 differences in the model, although the
RM5271 data sheet lists MUL as a difference from the baseline instruction set.
The R5000 has the same wake rules (``/r5000/wait-ie-clear`` and
``/r5000/wait-im-clear``). They are *inferred* there: no R5000 document held
describes WAIT, and the NEC VR5000 manual (chapter 18, page 303) gives the same
exits. Linux idles an R5000 with the IE-enabled ``r4k_wait``, so it is no
evidence for the IE-clear wake on this part.
Only MAD and MADU are Reserved Instruction on the R5000 model. WAIT is a
coprocessor 0 instruction, so outside kernel mode it needs Status.CU0, which
no test exercises.

.. _sgi-ip32-cpu-modules-rm7000a:

RM7000A, 350 MHz
================

.. list-table::
   :header-rows: 1

   * - Fact
     - Rating
     - Basis
   * - The PROM ``hinv`` prints ``350 Mhz RM7000``, 16 Kbytes of each primary
       cache, ``Secondary cache size: 256 Kbytes``, ``Ternary cache size: 1024
       Kbytes`` and 512 Mbytes. ``/proc/cpuinfo`` prints ``RM7000 V3.3  FPU
       V2.0``, ``BogoMIPS : 350.20`` and ``tlb_entries : 48``
     - *observed*
     - ``hinv`` and ``cpuinfo`` posted 2007-07-01, linux-mips list
       ``4687DCE2.8070302@gentoo.org``; :re:`chips devices/rm7000a/README.md#identity @22e43524de3e; observed;
       measurement`
   * - PRId ``0x00002733`` and FCR0 ``0x00002720`` from a Linux boot on an
       RM7000 O2
     - *observed* for the words. That they are the 350 MHz module's is
       *inferred*
     - linux-mips list ``4FE6195F.7030505@gentoo.org``: its owner posted the
       350 MHz listing above and the revisions match (3.3 and 2.0); :re:`chips devices/rm7000a/README.md#identity @54384fb55f09; observed;
       measurement`
   * - L1 16 KB and 16 KB, four-way. A figure of 32 KB and 32 KB is the RM5271
       module's
     - *observed* for the module, *established* for the part; 32 and 32 is
       refuted for this part
     - the PROM ``hinv``; both PMC-Sierra data sheets; :re:`chips
       platforms/ip32/cpu-modules.md#rm7000a-l1-16-kb-and-16-kb-against-32-kb-and-32-kb
       @54384fb55f09; observed; measurement`
   * - L2 256 KB on chip, four-way. L3 1 MB external, direct mapped
     - sizes *observed*; the organisation *established* for the part
     - the PROM ``hinv``; O2+ data sheet 3104; the data sheet; :re:`chips devices/rm7000a/README.md#caches-and-tlb @54384fb55f09; observed;
       measurement`
   * - JTLB 48 pairs on the module; 64 is a mode-bit option
     - *observed* for 48, *established* for the option
     - ``tlb_entries`` above; the data sheet; :re:`chips devices/rm7000a/README.md#caches-and-tlb @54384fb55f09; observed;
       measurement`
   * - Config IC 2, DC 2, SC (bit 31) 0, TC (bit 17) 0, SI (bits 21:20) 1
     - *inferred*
     - sizes from ``hinv``, fields from driver formulas. SE moves to bit 3 and
       TE is bit 12; both reset values are *unknown*
   * - Multiplier 3.5 (100 MHz SysClock): strap bits 7:5 = ``101`` and
       bit 20 = 1
     - *approximation*: the model's choice. The module's SysClock is *unknown*
     - only the 600 MHz article reports 100 MHz, by division, and it supplies
       no fact here. BogoMIPS 350.20 puts Count at 175.1 MHz but does not
       discriminate: 350.2 MHz is also 70 MHz times 5
   * - SGI part ``030-1733-00x``
     - *inferred*
     - two listings: the bukosek O2 table and one 4dwm index row
       (``030-1733-002``, the suffix *unknown* on one source). The stock list
       that prices the RM5200 and R12000 modules has none
   * - Cause IV at bit 24, IP[15:0] at 23:8
     - *established* as the position the data sheet's Table 11 gives, *unknown*
       for use
     - the data sheet's watch text says Cause[25:24] where Table 11 puts W2 at
       26 and W1 at 25; nothing on an O2 is shown to set either. Linux's bit 23
       is for the RM52xx and does not apply (:re:`chips devices/rm7000a/README.md#cause-register-vector-bit
       @54384fb55f09; established; spec page`)
   * - a second CP0 register set (CFC0 and CTC0), performance counters, Watch1
       and Watch2, PREF and PREFX
     - *established*
     - the data sheet (:re:`chips devices/rm7000a/README.md#isa-cp0-and-fpu @54384fb55f09;
       established; spec page`)
   * - 300 MHz RM7000 modules reported by owners
     - *unknown*
     - user statements with no pasted print; not a factory offering
   * - Count runs at half the pipeline clock
     - *software expectation*
     - Linux, NetBSD (:re:`chips devices/rm7000a/README.md#isa-cp0-and-fpu @54384fb55f09; software
       expectation; software`) and the PROM's speed print (:re:`chips
       software/firmware/ip32/prom-r5000.md#finding-the-cpu-clock @22e43524de3e;
       software expectation; software`). The RM7000 family manual, as
       transcribed, says Count runs at the pipeline rate (:re:`chips
       devices/rm7000a/README.md#family-manual-facts @22e43524de3e; inferred; spec
       page`), so the hardware rate is *unknown*

.. _sgi-ip32-cpu-modules-r12000:

R12000, 270 and 300 MHz
=======================

.. list-table::
   :header-rows: 1

   * - Fact
     - Rating
     - Basis
   * - IRIX ``hinv`` prints ``R12000 ... Revision: 2.3`` with FPU ``R12010 ...
       Revision: 0.0``, 1 Mbyte of secondary cache and 32 Kbytes of each
       primary, at 270 MHz and at 300 MHz. One 300 MHz listing prints
       revision 2.1
     - *observed*
     - eight listings from 1999 to 2004 (:re:`chips
       devices/r10000_identity/README.md#r12000-and-r12000a-modules-in-the-o2
       @54384fb55f09; observed; measurement`)
   * - PRId ``0x00000e23``: NetBSD prints ``MIPS R12000 CPU (0xe23) Rev. 2.3``
       on an O2. The print names no clock, so the word as the 270 or 300 MHz
       module's is *inferred*
     - *observed* for the print
     - :src:`dmesgd-5290 cpu0` (:re:`chips
       devices/r10000_identity/README.md#r12000-and-r12000a-modules-in-the-o2
       @54384fb55f09; observed; measurement`)
   * - PRId ``0x00000e21``
     - *inferred*
     - derived from the one printed revision 2.1
   * - the implementation byte is ``0x0e``, not NEC's ``0x09``, which is the
       R10000's
     - *observed* on the O2, *software expectation* in three drivers
     - :src:`dmesgd-5290 cpu0`; :src:`nec-vr10000-series-um-4 p. 229`; :re:`chips
       platforms/ip32/cpu-modules.md#prid-implementation-byte-0x09-against-0x0e
       @54384fb55f09; observed; measurement`
   * - FCR0 ``0x00000900``: implementation byte ``0x09``, revision 0
     - *observed*
     - :src:`dmesgd-5290 cpu0` (:re:`chips
       devices/r10000_identity/README.md#r12000-and-r12000a-modules-in-the-o2
       @54384fb55f09; observed; measurement`). "The FCR0 implementation stays ``0x09``" and
       "FCR0 is ``0x0900``" are the same reading: the word's bits 15:8 are
       ``0x09``
   * - TLB 64 pairs, L1 32 KB and 32 KB two-way, L2 1 MB two-way
     - *observed* as printed
     - :src:`dmesgd-5290 cpu0` (:re:`chips
       devices/r10000_identity/README.md#r12000-and-r12000a-modules-in-the-o2
       @54384fb55f09; observed; measurement`); NetBSD takes the L2 figures from the
       firmware's component tree, not from Config
   * - L2 line 64 bytes, so Config SB 0
     - *inferred*
     - NetBSD takes the line from the firmware's component tree, not from
       Config
   * - 300 MHz: SysClkDiv divide-by-3, code ``0101``, SysClock 100 MHz
     - *inferred*
     - CRIME 1.5 Table 5-2 and NEC Table B-1 (:re:`chips
       platforms/ip32/cpu-modules.md#sysclock-divisors-against-the-6667-mhz-o2-clock
       @54384fb55f09; inferred; spec page`)
   * - 270 MHz SysClkDiv
     - *unknown*
     - no table row; 90 MHz at divide-by-3 and 67.5 MHz at divide-by-4 are both
       legal
   * - SCClkDiv: CRIME 1.5 recommends code 2 (divide-by-1.5)
     - *inferred* for the shipped modules
     - :src:`sgi-crime-1.5-spec Table 8-1, p. 8-5` (:re:`chips
       platforms/ip32/cpu-modules.md#sysclock-divisors-against-the-6667-mhz-o2-clock
       @54384fb55f09; inferred; spec page`)
   * - DSD (Config bit 24)
     - *unknown*
     - no Config word has been printed. OpenBSD sets Status.DSD itself on every
       O2 R12000 (*software expectation*; :re:`chips platforms/ip32/cpu-modules.md#dsd-delay-speculative-dirty
       @54384fb55f09; software expectation; software`)
   * - SGI parts ``030-0994-001`` (270 MHz) and ``030-0993-001`` (300 MHz)
     - *inferred*
     - the family from three listings (the stock list, the bukosek O2 table and
       the 4dwm index), ``-001`` from two (the list and the index)

.. _sgi-ip32-cpu-modules-r12000a:

R12000A, 400 MHz
================

.. list-table::
   :header-rows: 1

   * - Fact
     - Rating
     - Basis
   * - IRIX ``hinv`` prints ``R12000 ... Revision: 3.5``, 2 Mbytes of
       secondary cache and 32 Kbytes of each primary (the clock prints as 401
       in some listings)
     - *observed*
     - five listings from 2001 to 2005 (:re:`chips
       devices/r10000_identity/README.md#r12000-and-r12000a-modules-in-the-o2
       @54384fb55f09; observed; measurement`)
   * - PRId ``0x00000e35``
     - *inferred*
     - derived from the printed revision. A 360 MHz R12000 revision 3.5 in an
       Origin 200 prints ``CPU revision is: 00000e35`` (linux-mips list
       ``20050305150227.GA27220@spartan.ac.BrockU.CA``), *observed* for that
       machine, which is not an O2
   * - FCR0 ``0x00000900``
     - *inferred*
     - the same FPU print on every listing; the Origin 200 prints the raw word
   * - 400 MHz: SysClkDiv divide-by-4, code ``0111``, SysClock 100 MHz
     - *inferred*
     - CRIME 1.5 Table 5-2 and NEC Table C-1 (:re:`chips
       platforms/ip32/cpu-modules.md#sysclock-divisors-against-the-6667-mhz-o2-clock
       @54384fb55f09; inferred; spec page`). EC code 3 (divide-by-2,
       200 MHz) has no source
   * - SCClkDiv code 3 (200 MHz)
     - *inferred*
     - code 2 would give 266.7 MHz at 400 MHz, above the 200 MHz SSRAM limit
       in the first NEC data sheet (:re:`chips
       devices/r10000_identity/README.md#r12000-and-r12000a-modules-in-the-o2
       @54384fb55f09; inferred; spec page`)
   * - the module carries the A die
     - *unknown*
     - SGI's data sheet names the part R12000A and IRIX prints R12000. NEC's A
       part adds a 9-bit syndrome field, and no print shows which revisions are
       A parts
   * - SGI part ``030-1529-004``, "400MHZ CPU MODULE FOR O2, 2MB"
     - *inferred*
     - the family from three listings (the stock list, the bukosek O2 table and
       the 4dwm index), ``-004`` from two (the list and the index); ``-003``
       has one source and is *unknown*. The list names no processor, the 4dwm
       index says R12000A and the bukosek table says R12000
   * - the O2+ module's L2 is 2 MB
     - *observed*
     - ``hinv`` as above

What the model reports for the 400 MHz module follows the readings above.
Its reset word ``0x011a8e03`` decodes as DSD set, EC 7, SC 3, SS 2, SB 0 and
big-endian. EC and SC are the inferred values. DSD, Config bit 24, is
*unknown*; the word carries it set, an *approximation*
(:ref:`sgi-ip32-o2plus` gives the evidence). The A mode of the CPU is
refused, so the machine has a plain R12000 identity
(:ref:`sgi-ip32-o2plus`).

The 270 and 300 MHz modules take the same treatment with their own
inferred fields. The 300 MHz word ``0x01118a03`` is DSD set, EC 5, SC 2,
SS 1, SB 0 and big-endian. The 270 MHz module's SysClkDiv is *unknown*; its
word uses the same code 5 (``0101``, divide-by-3), an *approximation*: 270 MHz
over 3 is 90 MHz, inside the 87.5 to 100 MHz processor bus clocks of CRIME
1.5 Table 5-2, and 5 is the code the 300 MHz module is *inferred* to use,
with no source for this module. A guest reads the chosen code, not a
measured strap. These straps are fixed in the model data (``ip32.yaml``), not
catalogue properties. ``x-r12000-dsd`` and ``x-r12000-sysclk-div`` on the CPU
replace the word's DSD bit and EC field for development, and a launch without
them is the default. Each of these words is an *approximation*; the test that
tells it from other legal words is the Config0 read-back of a launch with no
strap given and of the overridden fields (``/o2/r12000-module-selection``,
``/o2/catalogue-default-straps``).

.. _sgi-ip32-cpu-modules-open:

Open items
==========

.. list-table::
   :header-rows: 1

   * - Item
     - State
     - What settles it
   * - Config word of any module
     - *unknown*
     - a Linux or NetBSD boot with a Config print, or a PROM CP0 dump, on an O2
   * - Strap word and SysClkDiv, SCClkDiv, multiplier
     - *unknown* as words; *inferred* readings above
     - the module's boot-mode PROM contents (an eight-lead serial PROM, per the
       600 MHz article) or a Config print
   * - DSD on the R12000 modules
     - *unknown*
     - a Config print. A model that sets it makes a choice
   * - Cause vector bit
     - RM5271 bit 23 *software expectation*; RM7000A bit 24 *established* for
       the table, *unknown* for use
     - the RM52xx and RM7000 family manuals, or a guest that sets the bit
   * - PRId bits 31:16 and the RM5271's raw FCR0
     - *unknown*
     - a boot print on an RM5200 O2
   * - RM7000A board revision and the suffix of ``030-1733-00x``
     - *unknown*
     - a second listing or a legible photograph
   * - 270 MHz R12000 SysClock
     - *unknown*
     - a table row, a Config print or the module's PROM
   * - Errata for the RM5271, RM7000A and R12000A
     - *unknown*
     - the vendor errata sheets

.. _sgi-ip32-cpu-modules-rm7000a-model:

The RM7000A CPU definition
==========================

``-cpu RM7000A`` is a bounded functional model of the part. Its Config
layout is not the R5000's (SE is bit 3 and TE bit 12), so it has its own policy in ``target/mips/rm7000a.c``. The properties
``rm7000a-ep`` (write-back pattern, 0 to 8), ``rm7000a-se``, ``rm7000a-te``
and ``rm7000a-si`` (Config bits 21:20, 0 to 3) have no default in the CPU: no
source gives the factory straps, so a ``-cpu`` launch on another board without
one is refused, and ``o2.c`` sets the four on the O2. ``rm7000a-si`` has no
CPU default although a 1 MB tertiary cache reads as 1 under the OpenBSD formula
above: that reading is *inferred*, and the module's strap is *unknown*. The
rows below carry the rating of what the model does, not of the part.

.. list-table::
   :header-rows: 1

   * - Behaviour
     - Rating
     - Discriminating test
   * - PRId ``0x00002733`` and FCR0 ``0x00002720``
     - *approximation*: the O2 words, tied to the 350 MHz module by inference
     - ``/rm7000a/reset`` reads both back
   * - Config reset image: IC 2, DC 2 (16 KB each), IB and DB 32-byte lines,
       SC 0, TC 0, K0 3, big-endian bit from the machine; EP, SE, TE and SI
       from the inputs
     - *approximation*. The sizes are *observed*; K0 has no reading
     - ``/rm7000a/reset``, ``/rm7000a/legal-modes``
   * - EC (30:28) reads 5 and CLK (bit 16) reads 1, the codes for times 3.5
     - *approximation*, as the multiplier is (:re:`chips
       devices/rm7000a/README.md#clock-and-strap-codes @22e43524de3e; inferred;
       spec page`)
     - ``/rm7000a/reset``, ``/rm7000a/migration-old-config``,
       ``/o2/rm-composition``
   * - SB (23:22) reads 1 (32-byte secondary lines), EM (14) and EB (13) read
       1, EW (19:18) reads 0
     - fixed by the RM7000 family manual; *inferred* for the RM7000A
       (:re:`chips devices/rm7000a/README.md#family-manual-facts
       @2968f71f4f19; inferred; spec page`). IRIX's cache-error path reads SB
       (:re:`crime
       software/kernel/r5000.md#config-fields-the-kernel-writes-on-an-r5000
       @49451812c26b; software expectation; software`)
     - ``/rm7000a/reset``
   * - Config writes reach K0, SE and TE only; every other bit is read-only,
       and TE does not touch SE
     - *approximation*: the write mask is *unknown*, and drivers are *software
       expectation* for these three bits
     - ``/rm7000a/config``
   * - Required inputs are immutable after realize and checked on migration
     - model rule
     - ``/rm7000a/missing-invalid-modes``, ``/rm7000a/immutable-modes``,
       ``/rm7000a/migration``
   * - 48 TLB pairs: entry 47 usable, an index of 48 refused
     - *observed* for 48 on the module
     - ``/rm7000a/tlb``
   * - Status writes use the R5000 mask. Cause writes reach the two software
       interrupt bits only, so IV (bit 24) and IP15:8 read zero
     - *approximation*: the data sheet calls Status unchanged from the RM5200
       family, and the Cause positions are *unknown* for use
     - ``/rm7000a/status-cause``
   * - CFC0 and CTC0 of registers 18, 19, 20, 26 and 27 (IPLLO, IPLHI,
       IntControl, two imprecise-error registers) store and return the value,
       with every bit stored. Any other register number raises Reserved
       Instruction. IntControl, the priorities and the vector spacing have no
       effect
     - *approximation*: the registers are *established*, their layouts
       *unknown*; CFC0 and CTC0 are 0x40400000 and 0x40c00000 in the binutils
       opcode table (*software expectation*)
     - ``/rm7000a/control-space``, ``/rm7000a/migration``
   * - Info (CP0 register 7) reads zero, so a driver testing bit 29 sees a
       48-entry JTLB. Writes are logged and dropped. The RE page gives SS = 2
       for the 256 KiB secondary, which the model does not report; IRIX
       6.5.30 still prints 256 KB on the model
     - *approximation*: bit 29 is a *software expectation* (Linux), and SS is
       the family manual's, *inferred* for the RM7000A (:re:`chips
       devices/rm7000a/README.md#family-manual-facts @22e43524de3e; inferred; spec
       page`)
     - ``/rm7000a/data-space``
   * - PerfCtrl (22), WatchMask (24) and PerfCount (25) store and return the
       value. Watch1 and Watch2 (18, 19) keep 64 bits. Nothing counts and no
       watch, counter or priority exception or interrupt is raised
     - *approximation*: the registers are *established*, the WatchMask packing
       and the event rules are *unknown*
     - ``/rm7000a/data-space``, ``/rm7000a/watch-no-exception``
   * - Cause IV (bit 24) reads zero and each write that sets it is logged. The
       exception and interrupt vector stays the general one
     - *approximation*: the position is *established* in Table 11 of the data
       sheet and *unknown* for use
     - ``/rm7000a/cause-iv``
   * - MAD and MADU (SPECIAL2 functions 0 and 1) add the product into HI and
       LO, signed and unsigned. MSUB, MSUBU, CLZ and CLO stay Reserved
       Instruction, as they are not among the part's named instructions
     - the instructions are *established*, their encoding *inferred*: GNU
       binutils ``mips-opc.c`` lists ``mad`` and ``madu`` for the R4650 family
       only (flag ``P3``, ``INSN_4650``, which ``mips.h`` also grants
       RM7000), and the data sheet gives the names without encodings
     - ``/rm7000a/mad-madu``
   * - MUL executes. WAIT executes without a trap and stays halted until an
       interrupt, NMI or reset. An interrupt line whose IM bit is set resumes
       it at the next instruction even with IE clear, taking no exception. A
       line whose IM bit is clear leaves it halted
     - *established* that both exist and that INT[9:0]*, NMI*, the timer and
       the resets end standby (data sheet section 4.36, page 42). The wake
       with IE clear is *inferred* (the section lists no Status condition)
       and a *software expectation* of OpenBSD (``cpu_idle_cycle_rm7k``) and
       Linux (``rm7k_wait_irqoff``, which runs with IE already off in its
       caller). That the CPU resumes without taking the interrupt is
       *inferred*, as for the RM5271. Honouring IM is an *approximation*:
       the data sheet does not say whether a masked line also ends standby
     - ``/rm7000a/mul``, ``/rm7000a/wait`` (interrupts and IM clear, only an
       NMI wakes), ``/rm7000a/wait-ie-clear``, ``/rm7000a/wait-im-clear``
   * - CACHE operations, including the secondary and tertiary codes in the
       evidence above, complete as no-ops. Index Load Tag returns no tag
       stored earlier
     - *approximation*: Linux probes the tertiary size through the tags and
       would misdetect
     - ``/rm7000a/cache-ops``, ``/rm7000a/cache-tag-gap``
   * - The on-chip secondary and the tertiary cache are coherent RAM
     - *approximation*: no incoherence for software to manage
     - ``/rm7000a/coherent-ram``
   * - Count runs at half the clock input
     - *approximation*: the PROM and Linux need half, a *software
       expectation*; the RM7000 family manual, as transcribed, says the
       pipeline rate. The hardware rate is *unknown*
     - ``/rm7000a/count-divider``
   * - Reset and warm-reset behaviour, the Status.XX gating of MIPS IV and
       the 64-bit address-mode rules are the R5000 definition's
     - inherited *approximation*: the R5000 rules are NEC R5000 text, and the
       RM7000A sheet's reset values are *unknown*, so they do not transfer
       as fact. Status has the R5000 mask because the data sheet calls it
       unchanged from the RM5200 family
     - the R5000 cases in ``r5000-cpu-test``; none is RM7000A-specific
   * - Registers reset to zero where the sheet gives no reset value (Watch1,
       Watch2, WatchMask, PerfCtrl, PerfCount, the control set)
     - *approximation*: reset values are *unknown*
     - ``/rm7000a/reset`` reads each as zero after power-on and after a reset
       that follows nonzero writes

What the stock software does with these caches, *software expectation*: PROM
4.14 and later clears Config bits 12 and 3 and writes the data-cache tag to
TagHi (:re:`chips software/firmware/ip32/prom-sloader.md#cache-and-tlb-initialisation-established-r10000-read-r5000-rm52xx-and-rm7000-branches-read-and-run-under-an-emulator
@2968f71f4f19; software expectation; software`). The IRIX 6.5.30 kernel sets
bit 3, sizes the external cache from bit 17 and bits 21:20, so 1 MiB with TC 0
and SI 1, and issues CACHE ``0x16`` and ``0x02`` (:re:`crime
software/kernel/r5000.md#cache-and-tlb-set-up-on-an-r5000 @f8d0f2778a4f;
software expectation; software`). The PROM firmware's own RM7000 cache
routine has not been read, *unknown*.

Not in the model: the instruction watch exception (Cause code 16), the
performance counter interrupt and the tertiary and secondary Fill and Page
Invalidate effects.

Model limits
============

The model offers the RM5271 and RM7000A modules. Its R5000, R10000 and
R12000 definitions are described in :ref:`sgi-ip32-processor`, :ref:`sgi-ip32-r5000` and :ref:`sgi-ip32-o2plus`; the
identity words the model reports for them are model selections. Cache contents
are not modelled, so the 1 MB and 2 MB secondary caches and the RM7000A's
256 KB and 1 MB caches are ordinary coherent memory, an *approximation*.

.. _sgi-ip32-cpu-modules-straps:

Strap values
============

Each Config field that a module's strap sets and no source gives is fixed for
the module, a model choice and an *approximation*. A guest reads the
choice, not a measured strap, and each real value is *unknown*. The test that
tells the choice from other legal values is the Config0 read-back of a launch
that passes no strap. ``x-r5000-ec`` and ``x-r5000-ep``, and the RM7000A's
``rm7000a-ep``, ``rm7000a-se``, ``rm7000a-te`` and ``rm7000a-si``, override the
choice on the CPU for development only. No catalogue property or launcher option
names them. Each
R5000 and R12000 value is an *approximation*, approved by the owner
2026-11-29, and fixed module data by the owner's decision of 2026-11-29
(:ref:`sgi-ip32-approvals`).

.. list-table::
   :header-rows: 1

   * - Module
     - Fixed value
     - Limitation and test
   * - R5000, 200 MHz (``o2``)
     - EC 0 and EP 0 (``x-r5000-ec``, ``x-r5000-ep``)
     - A fitted EC or EP that differs goes unseen.
       ``/o2/catalogue-default-straps`` reads EC 0 and EP 0;
       ``r5000-cpu-test.c`` reads back other values through the overrides
   * - RM5271, 300 MHz (``o2``)
     - EC 1 (times 3, an *approximation*) and EP 0
     - No strap word has been printed, and whether EC mirrors the multiplier
       on this part is *unknown*. ``/o2/catalogue-default-straps`` and
       ``/o2/rm-composition`` read them
   * - RM7000A, 350 MHz (``o2``)
     - EP 0, SE 0, TE 0 and SI 1, with EC 5 and CLK 1 in the CPU definition
     - SE and TE reset state is *unknown*; the PROM clears both. SI 1 is
       *inferred* from the 1 MiB print. ``/o2/catalogue-default-straps`` and
       ``/o2/rm-composition`` read Config0
   * - R12000, 270 and 300 MHz (``o2``)
     - word ``0x01118a03``: DSD set, EC 5 (divide-by-3), SC code 2, SS 1,
       SB 0. EC 5 and SC 2 are *inferred* at 300 MHz. The 270 MHz module
       takes the same word, an *approximation*
     - DSD and the 270 MHz SysClkDiv are *unknown*, so the word carries a
       stated choice and no required input. ``/o2/r12000-module-selection``
       and ``/o2/catalogue-default-straps`` read Config0 ``0x6d118a03``;
       ``x-r12000-dsd`` and ``x-r12000-sysclk-div`` move the two fields
   * - R12000, 400 MHz (``o2plus``)
     - word ``0x011a8e03``: DSD set, EC 7 (divide-by-4), SC code 3, SS 2,
       SB 0. EC and SC are *inferred*, DSD an *approximation*
     - The word once carried EC 3, which has no source. DSD is a choice no
       source supports. ``/o2/o2plus-dsd-input`` reads Config0 ``0x6d1a8e03``
       by default and ``0x6c1a8e03`` with ``x-r12000-dsd=0``

In the RM5271 and RM7000A rows a guest reads the model's choice, not a
measured strap. Factory EC, EP, SE, TE and SI are *unknown* for both modules:
the data sheets, the family manual, the ``hinv`` and ``cpuinfo`` captures and
the OpenBSD boot print give no factory Config word or mode stream.

Tests
=====

``tests/qtest/sgi-o2-test.c`` checks the R12000 identity inputs, the DSD
and SysClkDiv inputs and the refusal of the A mode,
``tests/qtest/r5000-cpu-test.c`` the R5000 and RM5271 definitions and
``tests/qtest/rm7000a-cpu-test.c`` the RM7000A definition. The ``rm``
cases of ``sgi-o2-test.c`` launch the RM5271 and RM7000A offerings.
