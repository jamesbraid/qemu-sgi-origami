.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-octane-smp-design:

Two-processor Octane: design
============================

This note plans a two-processor ``octane`` and ``octane2`` machine, so that
SMP kernels (IRIX, Linux, OpenBSD and the Windows NT multiprocessor kernel)
can run. It is a plan, not a contract: nothing here is implemented, and no
statement below about HEART or the IP30 board is a hardware claim until the
manual pages carry it with a rating (:ref:`sgi-ratings`). Each commit in the
plan lands with its manual page change and a qtest seen to fail without it.

Today ``octane_realize()`` refuses ``-smp`` other than 1, the catalogue gives
both products one CPU slot, and :ref:`sgi-ip30-missing` lists the second
processor as missing. HEART already holds four interrupt masks, but only mask
0 drives all five processor levels; masks 1 to 3 drive level 4 alone, and
the processor ID register always reads zero.

How the other SGI SMP machines start their processors
-----------------------------------------------------

The SN0 machines (Origin 200 and 2000, ``hw/mips/sgi/sn0.c``) and the SN1
nodes behind Fuel, Tezro and Origin 3000 (``hw/mips/sgi/sn1-node.c``) build
every processor at realize and let all of them run the stock PROM from the
reset vector. The emulator implements no launch protocol: the PROM elects a
master and parks the others through registers of the node ASIC, and the
kernel later releases them through PROM data structures in memory. The node
ASIC tells processors apart by the calling vCPU, ``current_cpu->cpu_index``
less the node's first index (``sgi_hub_read_processor_number()`` in
``hw/misc/sgi-hub.c``), which is thread-local and so sound under
multi-threaded TCG.

The Octane follows the same shape. What carries over:

- Building each CPU with its clock, ``cpu_mips_irq_init_cpu()`` and
  ``cpu_mips_clock_init()`` and the catalogue's processor part, as
  ``sn0_node_create_cpus()`` does per slice.
- A ``cpu-base``/``processors`` pair on the node ASIC naming which vCPUs it
  serves, and a requester function built on ``current_cpu``.
- Halting and releasing a processor with ``async_run_on_cpu()`` work that
  sets ``cs->halted`` on the processor's own thread, as the Hub's processor
  enable does (``sgi_hub_set_cpu_enable()``). Octane needs this only if the
  processor-disable bits hold a processor (gap G5 below).
- ``sgi_cpu_restart()`` in ``hw/mips/sgi/sgi-cpu.c`` already restarts every
  CPU in one exclusive section, so ``x-cpu-byte-order`` needs no new code.
- The bare-metal two-CPU qtest scaffolding of
  ``tests/qtest/sn0-mttcg-test.c`` (``sgi-mips-emit.h``, ``sgi-wait.h``) and
  the ``-M octane -bios IMAGE`` pattern of ``tests/qtest/sgi-heart-cpu-test.c``.

What does not carry over: the Hub's polled-read assists and peer kicks
(``sgi_hub_kick_polled_peer()``), which exist because the SN PROM rendezvous
through Hub pending registers under round-robin TCG. Whether the IP30 PROM
polls HEART or memory while it parks the second processor is unknown (G3).
None should be added before a trace shows the PROM needs one.

Proposed model
--------------

- **Processors.** ``-smp 1`` or ``-smp 2`` on both machines, offered by the
  catalogue. vCPU *n* is HEART processor *n*. Both start at the reset vector
  when the machine resets and run the user's PROM; the emulator does nothing
  to launch the second.
- **Interrupt outputs.** HEART's ``processor`` GPIO outputs become five per
  processor, line ``5 * n + level``, each high while a bit of that level is
  pending and set in mask *n* (bit 63 still gated as today). Processor 0's
  lines keep their numbers, so ``octane.c`` wires processor 1's IP2 to IP6
  to lines 5 to 9.
- **Requester identity.** HEART gains ``cpu-base`` and ``processors``
  properties. A processor-interface access from a vCPU in range uses that
  processor's number: the processor ID register returns it, the masked
  pending register (``0x10038``) uses its mask (subject to G6), and the ECC
  record's requester field (bits 44:43) uses it in place of the raw
  ``cpu_index``. An access with no vCPU (qtest, DMA) is processor 0, as now.
- **Status.** Bits 7:4 of the status word depend on G1; until it is closed
  the model keeps today's word.
- **Inter-processor interrupts** need no new mechanism: a store to set
  pending (``0x10020``) already raises every processor whose mask holds the
  bit, once the outputs above exist.
- **Timers.** Each R10000 has its own CP0 Count and Compare; HEART's counter
  stays one shared register. No per-processor HEART timer is modelled.
- **Coherence.** QEMU memory is coherent between vCPUs whatever the cache
  algorithm, so CCA 3 and CCA 5 behave the same. That is an approximation the
  manual page must state (G12); no discriminating test exists inside QEMU.
- **Locking.** HEART's register windows stay under the BQL. Raising another
  processor's line from a vCPU thread goes through ``qemu_set_irq()`` under
  the BQL, which kicks the target vCPU. No lockless path is added until a
  measured guest needs one.

Commit plan
-----------

Each commit builds and passes its tests alone. Sizes are production lines,
test lines and manual page lines.

1. **docs/system/mips/sgi: state the two-processor HEART contract.**
   ``hardware/heart.rst`` (identity, interrupts, limits) and ``ip30.rst``
   (products, topology, missing devices): the rated facts G1 to G6 settle.
   Manual page before device, so this goes to independent evidence review
   first. No code. About 80 page lines. Blocked on G1, G2, G5 and G6.

2. **hw/misc/sgi-heart: drive all five levels of every processor.**
   ``hw/misc/sgi-heart.c``, ``include/hw/misc/sgi-heart.h``
   (``HEART_PROCESSOR_LINES`` becomes 20). About 25 production lines, 70
   test lines. Fail-first test in ``tests/qtest/sgi-heart-test.c``,
   ``/heart/processor-levels``: for processors 1 to 3 and each level, set
   one bit of that level in mask *n* and in pending; assert line
   ``5 * n + level`` high and processor 0's lines low. It fails today because
   levels 0 to 3 of processors 1 to 3 drive nothing. The existing
   ``/heart/processor-error-lines`` moves to the new line numbers. Evidence:
   G-E5 below; the wiring itself stays an *approximation* compatible with the
   drivers.

3. **hw/misc/sgi-heart: answer per-processor registers for the requester.**
   ``cpu-base`` and ``processors`` properties; processor ID, masked pending
   and the ECC requester field. About 40 production lines. Its fail-first
   test needs two vCPUs, which only commit 4 provides, so commits 3 and 4
   land together, or 3 is folded into 4. Standalone test
   ``/heart/processors-property`` refuses ``processors=0`` and ``5``.

4. **hw/mips/sgi: fit a second processor to the Octane and Octane2.**
   ``hw/mips/sgi/octane.c`` (build ``smp.cpus`` CPUs, each with the
   count-sample window, the catalogue part and its five lines; pass
   ``cpu-base=0`` and ``processors``), ``models/layers/assemblies/ip30.yaml``
   (``cpu_slots_per_node: 2``), ``models/layers/products/octane*.yaml``
   (``supported_cpu_populations: [[1], [2]]`` and an ``offered`` list with
   ``processors_per_node``, as ``origin200.yaml`` does),
   ``models/layers/modules/octane*.yaml`` (``cpu1`` and its SysAD
   connection, the dual module's board record), the
   ``architectures/ip30.yaml`` processor variants the dual modules need, and
   the regenerated ``sgi-machines.json``. About 60 production, 60 catalogue
   and 250 test lines. Fail-first tests, new file
   ``tests/qtest/octane-smp-test.c``, each run with
   ``-accel tcg,thread=multi`` and with ``thread=single``:

   - ``/octane/smp/processor-id``: a ``-bios`` image where every CPU reads
     ``0x0ff50000`` and stores ``0x5a00 | id`` at ``MAILBOX + 8 * id``; both
     words appear. Fails today: ``-smp 2`` is refused.
   - ``/octane/smp/ipi``: CPU 1 sets bit 47 in mask 1, enables IP4 and waits;
     CPU 0 stores ``1 << 47`` to ``0x0ff10020``. CPU 1 takes the interrupt
     with Cause IP4 set and clears it through ``0x0ff10028``; CPU 0 sees no
     interrupt.
   - ``/octane/smp/masked-pending``: with different masks per processor, each
     CPU's read of ``0x0ff10038`` returns pending ANDed with its own mask
     (only if G6 supports that rule).
   - ``/octane/smp/restart-le``: ``x-cpu-byte-order=little`` restarts both
     CPUs little-endian at ``x-restart-entry``.
   - ``/octane/smp/migrate``: migration with both CPUs mid-spin.

   The ``query-sgi-machines`` catalogue test gains the two-processor
   offering. Blocked on G11 for the module identity and clock.

5. **hw/mips/sgi/octane: hold a disabled processor.** Only if G2 shows the
   processor-disable bits stop a processor. ``hw/misc/sgi-heart.c`` exposes a
   processor-disable output per processor, ``octane.c`` halts and releases
   the vCPU on its own thread. About 50 production, 80 test lines.
   Fail-first test ``/octane/smp/disable-holds``: with mode bit 61 set,
   CPU 1 stores nothing; clearing it lets CPU 1 run from wherever G2 says.
   Without G2 this commit does not exist.

6. **Guest acceptance, no code.** Stock IP30 PROM with ``-smp 2``: the
   maintenance menu and ``hinv`` report two processors. IRIX 6.5.30
   ``mpadmin -s`` lists two processors; Linux and OpenBSD SMP kernels bring
   up CPU 1. Boot logs go to the evidence store; a functional test like
   ``tests/functional/mips64/test_sn0_smp.py`` keeps the PROM case. The NT
   multiprocessor kernel waits on G14.

Gap list
--------

Ratings follow :ref:`sgi-ratings`. "Software expectation" means a public
driver or shipped binary uses the register that way; it says nothing about
power-on state.

Established
~~~~~~~~~~~

G-E1. **Dual-processor Octanes shipped.** *OCTANE Technical Report*, standard
configurations, printed page 7-1, cited at :ref:`sgi-ip30-topology`. A
published inventory reads ``2 250 MHZ IP30 Processors``, R10000 revision 3.3,
1 MiB secondary cache, 256 MiB (Usenet post held in the hinv-archive
repository, ``docs/reviews/extractor-full-output-facts.jsonl`` at
``548fbc742ff6``), *observed*. An Octane2 with two 600 MHz R14000s is listed
in chips ``platforms/ip30/xio-slots.md`` at ``5b7b40e838f9``, *observed*.

G-E2. **HEART has four processor masks.** ``0x10000 + 8n``, *n* 0 to 3:
:ref:`sgi-heart-registers` (*approximation* for the model, register offsets
a *software expectation*); chips ``devices/heart/README.md`` at
``5b7b40e838f9`` grades IMR0 to IMR3 *established* (``heart_mlreset`` clears
all four). Linux ``arch/mips/sgi-ip30/ip30-smp.c`` at ``db2ddb871435`` says
only two processors are physically possible (``MP_NCPU 2``), a *software
expectation*.

G-E3. **The processor ID register names the reader.** ``0x50000``: chips HEART
README, PRID row, *established* (``getcpuid`` and ``VEC_dbe`` index the
per-processor mask with it); OpenBSD ``sys/arch/sgi/include/asm.h`` lines
16-25 at ``2df91d80c104`` (``HW_GET_CPU_PRID``); Linux ``heart.h`` comment
"CPU ID of CPU currently accessing HEART". *Software expectation* on
:ref:`sgi-heart-identity`.

G-E4. **Inter-processor interrupts are pending bits set through 0x10020.**
Bit 46 + *n* interrupts processor *n* and is cleared through ``0x10028``:
chips HEART README (``sendintr``, ``clear_cpu_intr``), *established* as
software use; OpenBSD ``xheartreg.h`` ``HEART_ISR_IPI(c)``; Linux
``ip30-smp.c`` uses 46 + *n* for reschedule and 48 + *n* for call-function,
a software convention. Bit 42 + *n* is the debug stop
(``debug_stop_all_cpus``, chips). :ref:`sgi-heart-interrupts`, *software
expectation*.

G-E5. **Mask n selects processor n's interrupts on every level.** Linux
``ip30-irq.c`` lines 99-128 and 247-259 at ``db2ddb871435`` read
``imr[cpu]`` for levels 0-2 and install each CPU's IPI bits in its own mask;
OpenBSD ``xheart.c`` lines 424-477 at ``2df91d80c104`` keep one mask per CPU
over all levels; IRIX ``heart_mlreset`` arms 42 + *n*, 46 + *n* (level 2),
59 + *n* and 63 (level 4) in IMR[*n*] (chips HEART README). Each a *software
expectation*; that HEART wires mask *n* to processor *n*'s IP2 to IP6 is
*inferred* from them.

G-E6. **Per-processor error vectors and latch fields.** Vector 59 + *n* is
processor *n*'s bus error and 63 the HEART exception, armed per processor.
Processor number fields: bus error miscellaneous bits 22:21, PIU access error
bits 21:20, widget PIO error upper bits 23:22, PIO read timeout bits 19:18,
memory error bits 44:43. Chips HEART README, *established* from
``dobuserr_common``; :ref:`sgi-heart-ecc` for bits 44:43.

G-E7. **Processor-disable and processor-active fields exist.** Linux
``heart.h`` lines 158-160 and 237-239 name mode bits 63:60
``HM_PROC_DISABLE`` and status bits 7:4 ``HEART_STAT_PROC_ACTIVE``, a
*software expectation*. Chips HEART README: the PROM tests mode bits 63:60,
*established* as accesses. :ref:`sgi-heart-identity` and
:ref:`sgi-heart-memory`: on the one-processor model the PROM sets bits 61-63,
*software expectation* observed on the model. The reference Octane2, one
processor, reads status ``0x8118``, *established* for that board.

G-E8. **The PROM elects the lowest active processor as boot master** from the
status word and changes processor-disable bits while starting other
processors. Origami ``docs/datasheets/ip30-heart.md`` at ``526bd6c1636``,
section "Interrupt and timer registers", *software expectation* (IRIX 6.5.7
PROM, recorded there by a source reader). NVRAM holds a CPU-disable word and
a ``bootmaster`` variable (chips ``platforms/ip30/prom-environment.md``,
*established*).

G-E9. **The kernel launches the second processor through MPCONF.** 128-byte
records from physical ``0x600``, one per processor: magic ``0xbaddeed2`` at
``+0x00``, PRId ``+0x04``, physical and virtual ID ``+0x08``, ``+0x0c``,
secondary cache size ``+0x10``, launch pointer ``+0x18``, rendezvous
``+0x20``, stack ``+0x40``, launch parameter ``+0x48``, rendezvous parameter
``+0x50``, idle flag ``+0x58``. The kernel writes stack and parameter, then
the launch pointer. OpenBSD ``sys/arch/sgi/sgi/ip30.h`` lines 58-80 and
``ip30_machdep.c`` lines 413-431 and 487-537 at ``2df91d80c104``; Linux
``ip30-smp.c``. *Software expectation*. The model already serves these bytes
from the 16 KiB alias of the first SDRAM bytes (Origami
``docs/datasheets/ip30-machine.md``, HEART low memory).

G-E10. **Per-processor timers are the CPUs' own.** CP0 Count runs at half the
processor clock, *established* (R10000 User's Manual 2.0, section 14.8,
cited at :ref:`sgi-ip30-processors`). Linux enables the CP0 compare
interrupt per CPU (``ip30_smp_finish``); HEART's counter is one register both
read, *software expectation*.

G-E11. **R10000 cache algorithms.** CCA 5 is coherent exclusive on write,
CCA 3 noncoherent, *established* from the R10000 manual (Origami
``docs/research/r10000-cca5-public-contract-20260928.md``). Linux switches
kseg0 to CCA 5 on IP30 SMP and says instruction bus errors follow otherwise
(``ip30-smp.c``), a *software expectation*.

G-E12. **IRIX serializes mask updates in software.** ``heart_imr_bits_rmw``
takes a per-processor lock (chips HEART README, *established*), so no HEART
atomic read-modify-write is required of the model.

Missing
~~~~~~~

G1. **Status word with two processors.** The value of bits 7:4 (presence,
running, or not disabled), and of bit 15 and the rest, on revisions 4 and F;
whether writing processor-disable bits changes it. Needed by commit 1 and by
the PROM's master election.

G2. **What processor-disable does.** Reset value of mode bits 63:60; whether
a set bit holds the processor in reset, stops its SysAD requests or only
masks it; what clearing it does (release at the reset vector, a soft reset,
nothing); which bits the PROM writes on a two-processor board and in what
order. Decides whether commit 5 exists.

G3. **The PROM's second-processor start.** Whether both processors leave reset
together and run the PROM; where the PROM parks the second (MPCONF launch
poll, its address and cache algorithm, or a HEART register such as pending
bit 46 + *n* or 42 + *n*); what it writes into MPCONF and when (magic, PRId,
IDs, cache size, ``fanloads``); its rendezvous and timeouts (the 12,500,000
tick waits of G-E8); what it prints or does when the second processor never
answers.

G4. **Boot-master choice.** What the ``bootmaster`` NVRAM variable and the
CPU-disable word do to the election in G-E8, and whether the PROM can boot
from processor 1.

G5. **Interrupt delivery to two processors.** A bit set in both masks: do both
processors see it (the model would raise both)? Whether HEART drives levels
0 to 3 of processors 1 to 3 at all (G-E5 is inferred). Which pin level 4
drives: Linux says IP6, the IRIX header comment IP7 (open in chips HEART
README); this already affects processor 0.

G6. **Masked pending (0x10038) with several processors.** Pending ANDed with
the reader's mask, with mask 0, or with all masks. IRIX's dispatcher
(``heart_intr``, chips) reads it on every processor and ANDs it with its own
argument, which does not settle it.

G7. **Timer bit 50 and compare.** Which processor a compare match interrupts,
if any. No supported guest uses it; listed so it is not invented.

G8. **NMI.** What source drives NMI on the IP30 and whether it reaches both
processors. OpenBSD's handler parks the non-primary processor
(``ip30_machdep.c`` lines 435-460), and the IRIX NMI entry saves state per
processor (chips ``software/kernel/ip30/support-routines.md``), which
suggests both, *inferred* at best.

G9. **SYNC (0x60000) and TRIGGER (0x40000).** Roles unknown (chips grades SYNC
*inferred* as a flush). Whether SYNC orders anything between processors.

G10. **Per-processor address-map state.** Whether HEART gives a processor any
private window or alias (for example its own view of the low 16 KiB or of
MPCONF), and whether HEART tags Crosstalk requests with the issuing
processor in a way a widget can see.

G11. **The dual processor module.** Part number, name and revision of its
one-wire record; one record for both processors or one each; which socket is
processor 0; which clock and cache pairings shipped (2 x 250 MHz R10000 is
observed, G-E1; others such as R12000 and the Octane2's R14000 pairs need a
source) and their PRIds; each processor's reset mode word, as for the
single-processor module (:ref:`sgi-ip30-processors`). Whether a dual module
needs a particular IP30 board or HEART revision.

G12. **Coherence obligations between two processors.** Whether HEART keeps the
two processors coherent (duplicate tags, interventions) only under CCA 5,
what happens to CCA 3 shared data on hardware, and how ``HM_IO_COH_EN``
(mode bit 14) behaves with two processors. The model cannot show
non-coherence; the answer fixes what the manual page states as the limit.

G13. **Reset scope.** Whether mode bit 22 (soft reset) and bit 23 (cold reset)
reset both processors, and whether either processor can be reset alone.

G14. **Windows NT on a two-processor IP30.** What NT's IP30 platform layer, or
the little-endian firmware that loads it, expects for starting the second
processor and for inter-processor interrupts: the MPCONF protocol of G-E9,
something else, or a processor already parked by that firmware. Decides how
``x-cpu-byte-order`` and ``x-restart-entry`` treat processor 1; today both
processors restart at the same entry.

G15. **Request limits.** What mode bits 59:57 (maximum processor requests)
mean with two processors. The model stores them; listed only so no limit is
invented.

Risks
-----

- **Multi-threaded TCG.** MIPS64 big-endian builds support it
  (``target/mips/cpu.c``), so ``qemu-system-mips64`` runs both processors on
  their own threads by default, including a guest restarted little-endian.
  LL/SC is emulated by compare-and-exchange on the value, so an ABA sequence
  can succeed where hardware fails; SN0 SMP runs have not shown it matter.
  A guest that polls HEART registers in a tight loop takes the BQL on every
  read; that costs speed, not correctness.
- **Round-robin TCG.** With ``thread=single`` a spinning processor holds its
  slice until the round ends. If the PROM's park loop has a short timeout
  (G3) it may expire before processor 0 runs; the Hub needed assists for
  exactly this. Test both modes before claiming either.
- **HEART locking.** Every HEART register access already runs under the BQL;
  an IPI store raises the other processor's line from the sender's thread
  under the same lock. Keep it so: a lockless pending read would need the
  release and acquire publication the Hub uses
  (``sgi_hub_int_modify()``).
- **Interrupt line resync.** ``sgi_heart_resync_cpu()`` after a CPU restart
  must drive all ten lines, not five.
- **Approximations stacking.** Status bits, disable semantics and masked
  pending are each unknown; a guest booting does not prove any of them. Each
  needs its own rating and discriminating test on the manual page.

Clean-room note
---------------

This design used the QEMU manual pages, Origami datasheets, the chips
repository, Linux and OpenBSD. Its author opened no IRIX source. Some facts
above reach it second hand: the Origami HEART datasheet and the chips HEART
page record facts a source reader took from the IRIX 6.5.7 tree, and they are
marked where used (G-E8, the IRIX header comment in G5).
