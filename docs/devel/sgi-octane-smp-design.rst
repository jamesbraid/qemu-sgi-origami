.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-octane-smp-design:

Two-processor Octane: design
============================

This note records how a two-processor ``octane`` and ``octane2`` machine is
built, so that SMP kernels (IRIX, Linux, OpenBSD and the Windows NT
multiprocessor kernel) can run, and where each open question about the
hardware stands. No statement below about HEART or the IP30 board is a
hardware claim until the manual pages carry it with a rating
(:ref:`sgi-ratings`); the pages are :ref:`sgi-heart-processors` and
:ref:`sgi-ip30-two-processors`.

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
- ``sgi_cpu_restart()`` in ``hw/mips/sgi/sgi-cpu.c`` already restarts every
  CPU in one exclusive section, so ``x-cpu-byte-order`` needs no new code.
- The bare-metal two-CPU qtest scaffolding of
  ``tests/qtest/sn0-mttcg-test.c`` (``sgi-mips-emit.h``, ``sgi-wait.h``) and
  the ``-M octane -bios IMAGE`` pattern of ``tests/qtest/sgi-heart-cpu-test.c``.

What does not carry over:

- The Hub's polled-read assists and peer kicks
  (``sgi_hub_kick_polled_peer()``), which exist because the SN PROM
  rendezvous through Hub pending registers under round-robin TCG. The IP30
  PROM parks the second processor on its own pending bit and then a memory
  word (G3), and no assist was needed.
- The Hub's way of holding a processor, ``async_run_on_cpu()`` work that sets
  ``cs->halted`` (``sgi_hub_set_cpu_enable()``). The Octane pauses the vCPU
  with ``cpu_pause()`` and resumes it with ``cpu_resume()``.

Model
-----

- **Processors.** ``-smp 1`` or ``-smp 2`` on both machines, offered by the
  catalogue. vCPU *n* is HEART processor *n*. Both start at the reset vector
  when the machine resets and run the user's PROM; the emulator does nothing
  to launch the second.
- **Interrupt outputs.** HEART's ``processor`` GPIO outputs are five per
  processor, line ``5 * n + level``, each high while a bit of that level is
  pending and set in mask *n* (bit 63 still gated by mode bit 13).
  ``octane.c`` wires processor *n*'s IP2 to IP6 to lines ``5 * n`` to
  ``5 * n + 4``.
- **Requester identity.** HEART's ``cpu-base`` and ``processors`` properties
  name the vCPUs it serves. A processor-interface access from a vCPU in
  range uses that processor's number: the processor ID register returns it,
  the masked pending register (``0x10038``) uses its mask (subject to G6),
  and the ECC record's requester field (bits 44:43) and the widget error
  latches use it. An access with no vCPU (qtest, DMA) is processor 0.
- **Status.** Bits 7:4 of the status word read ``0x30`` with two processors,
  one bit for each (G1), an *approximation*. A disable bit leaves them set.
- **Holding a processor.** HEART drives a ``processor-disable`` output per
  processor, high while mode bit 60 + *n* is set (G2), for the processors
  fitted; bits of absent processors are plain storage. ``octane.c`` queues
  the pause as work on the held vCPU's own thread, so it stops between
  instructions and an interrupt does not wake it. A release is a bottom half
  on the main thread, one main-loop pass after the store. That is the thread
  that pauses every vCPU for a reset, so a release cannot undo a pause in
  progress, and the bottom half does nothing while the machine is stopped
  or a reset runs, which resumes every vCPU itself. A released processor
  runs on where it stopped. A vm-state handler queues the pause again when
  the machine resumes, which resumes every vCPU. A system reset clears the
  mode register and so releases the hold, and the processor restarts at the
  reset vector. This is an *approximation*. Mode bit 22 is
  storage with no effect.
- **Module identity.** With ``-smp 2`` the processor module's one-wire record
  carries the catalogue's two-processor name, part and revision, because the stock PROM
  fails its CPU board NIC diagnostic when a ``PM10`` record accompanies two
  processors (observed on the model only). The Octane reads ``PM20``,
  ``030-0890-003`` and revision D, the Octane2 ``PM20360MHZ``,
  ``030-1591-001`` and revision B (G11).
- **Inter-processor interrupts** need no new mechanism: a store to set
  pending (``0x10020``) raises every processor whose mask holds the bit.
- **Timers.** Each R10000 has its own CP0 Count and Compare; HEART's counter
  stays one shared register. No per-processor HEART timer is modelled.
- **Coherence.** QEMU memory is coherent between vCPUs whatever the cache
  algorithm, so CCA 3 and CCA 5 behave the same. That is an approximation the
  manual page states (G12); no discriminating test exists inside QEMU.
- **Locking.** HEART's register windows stay under the BQL. Raising another
  processor's line from a vCPU thread goes through ``qemu_set_irq()`` under
  the BQL, which kicks the target vCPU. No lockless path is added until a
  measured guest needs one.

As built
--------

- **HEART** (``hw/misc/sgi-heart.c``, ``include/hw/misc/sgi-heart.h``): the
  ``cpu-base`` and ``processors`` properties, with a count outside 1 to 4
  refused at realize; twenty ``processor`` outputs and four
  ``processor-disable`` outputs; the requester functions above.
- **Machine** (``hw/mips/sgi/octane.c``): one CPU per ``-smp`` count up to
  the catalogue's slots, the interrupt wiring, the hold, and the module
  record. The catalogue lists populations ``[[1], [2]]`` for both products
  and the generator accepts them; ``hw/mips/sgi/catalogue/`` is regenerated.
- **Tests.** ``tests/qtest/octane-smp-test.c`` registers
  ``/octane/smp/refusals`` and, each under ``multi`` and ``single`` TCG as
  ``/octane/smp/{multi,single}/NAME``: ``processor-id``, ``ipi``,
  ``masked-pending``, ``ipi-both-masks``, ``requester-fields``,
  ``reset-both``, ``disable-holds``, ``release-while-stopped``,
  ``vcpu-holds``, ``stop-under-holds``, ``release-with-reset``, ``status``,
  ``restart-le``, ``migrate`` and ``migrate-held``, and ``cached-flash`` and
  ``cached-flash-peer``. ``tests/qtest/octane-test.c`` registers
  ``/octane/dual-module-identity`` and ``/octane2/dual-module-identity``.
  ``tests/qtest/sgi-heart-test.c`` registers ``/heart/processor-levels``,
  ``/heart/processor-error-lines``, ``/heart/processors-status``,
  ``/heart/processor-disable``, ``/heart/processors-zero`` and
  ``/heart/processors-five``.
- **Not tested.** A two-processor Octane2 PROM boot. A hand run of the stock
  PROM with ``-smp 2`` under multi-threaded TCG reached the command monitor,
  and ``hinv`` listed both processors; no functional test keeps it.
- **Cached flash reads.** The Bridge serves cached reads of the boot flash
  from the array while the chip is in command mode
  (``/octane/smp/{multi,single}/cached-flash(-peer)``,
  :ref:`sgi-ip30-flash-wiring`).

Gap list
--------

Ratings follow :ref:`sgi-ratings`. "Software expectation" means a public
driver or shipped binary uses the register that way; it says nothing about
power-on state.

Established
~~~~~~~~~~~

G-E1. **Dual-processor Octanes shipped.** *OCTANE Technical Report*, standard
configurations, printed pages 7-1 and 7-2 (Table 7.1), cited at
:ref:`sgi-ip30-two-processors`. A published inventory reads
``2 250 MHZ IP30 Processors``, R10000 revision 3.3, 1 MiB secondary cache,
256 MiB (a public Usenet post), *observed*. An Octane2 with two 600 MHz R14000s is
listed in chips ``platforms/ip30/xio-slots.md`` at ``22f89688``,
*observed*.

G-E2. **HEART has four processor masks.** ``0x10000 + 8n``, *n* 0 to 3:
:ref:`sgi-heart-registers` (*approximation* for the model, register offsets
a *software expectation*); chips ``devices/heart/README.md`` at
``91fc2593`` grades IMR0 to IMR3 *established* (IRIX's machine-level
reset clears all four). Linux ``arch/mips/sgi-ip30/ip30-smp.c`` at ``db2ddb871435`` says
only two processors are physically possible (``MP_NCPU 2``), a *software
expectation*.

G-E3. **The processor ID register names the reader.** ``0x50000``: chips HEART
README, PRID row, *established* (the kernel's processor-number routine and its data bus
error vector index the per-processor mask with it); OpenBSD ``sys/arch/sgi/include/asm.h`` lines
16-25 at ``2df91d80c104`` (``HW_GET_CPU_PRID``); Linux ``heart.h`` comment
"CPU ID of CPU currently accessing HEART". *Software expectation* on
:ref:`sgi-heart-identity`.

G-E4. **Inter-processor interrupts are pending bits set through 0x10020.**
Bit 46 + *n* interrupts processor *n* and is cleared through ``0x10028``:
chips HEART README (the kernel's send and clear routines), *established* as
software use; OpenBSD ``xheartreg.h`` ``HEART_ISR_IPI(c)``; Linux
``ip30-smp.c`` uses 46 + *n* for reschedule and 48 + *n* for call-function,
a software convention. Bit 42 + *n* is the debug stop
(the kernel's stop-all-other-processors code, chips). :ref:`sgi-heart-interrupts`, *software
expectation*.

G-E5. **Mask n selects processor n's interrupts on every level.** Linux
``ip30-irq.c`` lines 99-128 and 247-259 at ``db2ddb871435`` read
``imr[cpu]`` for levels 0-2 and install each CPU's IPI bits in its own mask;
OpenBSD ``xheart.c`` lines 424-477 at ``2df91d80c104`` keep one mask per CPU
over all levels; IRIX's machine-level reset arms 42 + *n*, 46 + *n* (level 2),
59 + *n* and 63 (level 4) in IMR[*n*] (chips HEART README). Each a *software
expectation*; that HEART wires mask *n* to processor *n*'s IP2 to IP6 is
*inferred* from them.

G-E6. **Per-processor error vectors and latch fields.** Vector 59 + *n* is
processor *n*'s bus error and 63 the HEART exception, armed per processor.
Processor number fields: bus error miscellaneous bits 22:21, PIU access error
bits 21:20, widget PIO error upper bits 23:22, PIO read timeout bits 19:18,
memory error bits 44:43. Chips HEART README, *established* from
the kernel's bus error handler; :ref:`sgi-heart-ecc` for bits 44:43.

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
processors: chips ``platforms/ip30/dual-processor.md`` at ``78940c07``, G3
and G4 (PROM at :src:`ip30-prom-4.17 0x1fc00878-0x1fc008a0`), *software
expectation*. NVRAM holds a CPU-disable word and
a ``bootmaster`` variable (chips ``software/firmware/ip30/prom-environment.md``,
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
from the 16 KiB alias of the first SDRAM bytes
(:ref:`sgi-ip30-address-map`).

G-E10. **Per-processor timers are the CPUs' own.** CP0 Count runs at half the
processor clock, *established* (R10000 User's Manual 2.0, section 14.8,
cited at :ref:`sgi-ip30-processors`). Linux enables the CP0 compare
interrupt per CPU (``ip30_smp_finish``); HEART's counter is one register both
read, *software expectation*.

G-E11. **R10000 cache algorithms.** CCA 5 is coherent exclusive on write,
CCA 3 noncoherent, *established* from the R10000 manual
(:src:`r10000-users-manual-2.0 p. 53`). Linux switches
kseg0 to CCA 5 on IP30 SMP and says instruction bus errors follow otherwise
(``ip30-smp.c``), a *software expectation*.

G-E12. **IRIX serializes mask updates in software.** Its read-modify-write of a
processor's mask takes a per-processor lock (chips HEART README, *established*), so no HEART
atomic read-modify-write is required of the model.

Missing
~~~~~~~

G1. **Status word with two processors.** The value of bits 7:4 (presence,
running, or not disabled), and of bit 15 and the rest, on revisions 4 and F;
whether writing processor-disable bits changes it. The PROM's master election
needs it.

Status: Partly closed. Bits 7:4 are one bit per processor slot, set for each
processor found and left set by a disable bit, a *software expectation*. That
they are fixed at reset is *inferred*. Bit 15 and any revision 4 against
revision F difference stay *unknown*. The model reads ``0x138`` on revision 4
and ``0x8138`` on revision F, an *approximation*. ``/heart/processors-status``
and ``/octane/smp/{multi,single}/status`` read the revision 4 word; no test
reads the revision F word or status with a disable bit set.

G2. **What processor-disable does.** Reset value of mode bits 63:60; whether
a set bit holds the processor in reset, stops its SysAD requests or only
masks it; what clearing it does (release at the reset vector, a soft reset,
nothing); which bits the PROM writes on a two-processor board and in what
order. Decides whether the model holds a processor.

Status: Partly closed. Mode bit 60 + *n* is processor *n*'s disable bit and
the PROM's writes and their order are a *software expectation*. A power-on
value of 0 and a set bit that stalls the processor with its state kept are
*inferred* from the PROM's sequence. The mechanism is *unknown*, and chips
does not say what the hardware does to a held processor. The model holds the
processor, and a clear resumes it where it stopped, an *approximation*. A
system reset clears the mode register and so releases the hold. Bits for
absent processors are plain storage, and mode bit 22 is storage with no
effect, each an *approximation*. ``/octane/smp/{multi,single}/disable-holds``
and ``/heart/processor-disable`` test it.

G3. **The PROM's second-processor start.** Whether both processors leave reset
together and run the PROM; where the PROM parks the second (MPCONF launch
poll, its address and cache algorithm, or a HEART register such as pending
bit 46 + *n* or 42 + *n*); what it writes into MPCONF and when (magic, PRId,
IDs, cache size, ``fanloads``); its rendezvous and timeouts (the 12,500,000
tick waits of G-E8); what it prints or does when the second processor never
answers.

Status: Closed as a *software expectation*: both processors run from the reset
vector, the lowest present number is master, the other polls pending bit 46 +
*n* with no timeout and then the word at physical ``0x2000``, the master
relaunches in two stages with IPI handshakes and a one-second wait per
processor, and a parked processor polls its launch word. That both run from
reset together is *inferred*, and the same clock edge is *unknown*. No assist
is added.

G4. **Boot-master choice.** What the ``bootmaster`` NVRAM variable and the
CPU-disable word do to the election in G-E8, and whether the PROM can boot
from processor 1.

Status: Closed as a *software expectation*: the lowest present processor is
master, ``bootmaster`` and the NVRAM CPU-disable word (magic ``0xb210``)
change it, and processor 1 can boot. The model needs nothing beyond
per-processor registers.

G5. **Interrupt delivery to two processors.** A bit set in both masks: do both
processors see it (the model would raise both)? Whether HEART drives levels
0 to 3 of processors 1 to 3 at all (G-E5 is inferred). Which pin level 4
drives: Linux says IP6, the IRIX header comment IP7 (open in chips HEART
README); this already affects processor 0.

Status: Mostly closed. Level 4 drives IP6, 3 IP5, 2 IP4, 1 IP3, 0 IP2, and
mask *n* filters pending into processor *n*'s pins, each a *software
expectation*; the model's processor 0 already uses IP6. Levels 0, 1 and 3
reaching processor 1 are *inferred* and modelled as an *approximation*, tested
by ``/heart/processor-levels``. A bit in two masks reaching both is a
*software expectation* for the HEART exception and *unknown* for device
vectors.

G6. **Masked pending (0x10038) with several processors.** Pending ANDed with
the reader's mask, with mask 0, or with all masks. IRIX's interrupt
dispatcher (chips) reads it on every processor and ANDs it with its own
argument, which does not settle it.

Status: Partly closed. Pending ANDed with the reader's own mask is *inferred*.
The model uses it, an *approximation* tested by
``/octane/smp/{multi,single}/masked-pending``.

G7. **Timer bit 50 and compare.** Which processor a compare match interrupts,
if any. No supported guest uses it; listed so it is not invented.

Status: Open, *unknown*: no known program arms bit 50 or writes compare. The
model raises no timer interrupt from compare.

G8. **NMI.** What source drives NMI on the IP30 and whether it reaches both
processors. OpenBSD's handler parks the non-primary processor
(``ip30_machdep.c`` lines 435-460), and the IRIX NMI entry saves state per
processor (chips ``software/kernel/ip30/support-routines.md``), which
suggests both, *inferred* at best.

Status: Partly closed. What drives NMI is *unknown*. Handlers that expect it
on both processors are a *software expectation*. The model has no NMI source.

G9. **SYNC (0x60000) and TRIGGER (0x40000).** Roles unknown (chips grades SYNC
*inferred* as a flush). Whether SYNC orders anything between processors.

Status: Partly closed. TRIGGER takes Cause then EPC and SYNC reads are
discarded, each a *software expectation*. Their roles inside HEART and any
ordering between processors are *unknown*. The model gives them no effect
between processors.

G10. **Per-processor address-map state.** Whether HEART gives a processor any
private window or alias (for example its own view of the low 16 KiB or of
MPCONF), and whether HEART tags Crosstalk requests with the issuing
processor in a way a widget can see.

Status: Partly closed. No known software uses a per-processor window or alias,
a *software expectation*; whether hardware has one is *unknown*. The error
latches record the processor, a *software expectation*.

G11. **The dual processor module.** Part number, name and revision of its
one-wire record; one record for both processors or one each; which socket is
processor 0; which clock and cache pairings shipped (2 x 250 MHz R10000 is
observed, G-E1; others such as R12000 and the Octane2's R14000 pairs need a
source) and their PRIds; each processor's reset mode word, as for the
single-processor module (:ref:`sgi-ip30-processors`). Whether a dual module
needs a particular IP30 board or HEART revision.

Status: Partly closed. One module record is read through HEART's one-wire
master and attached to the node, a *software expectation*. Public inventories
of dual machines print the module name and part, *observed* (chips G11 at
``78940c07``): ``PM20`` with ``030-0890-003`` at revisions G and D, and
``PM20360MHZ`` with ``030-1591-001`` at revision B. That the printed fields
are the one-wire record's is *inferred*, and an Octane2 carrying
``PM20360MHZ`` is *inferred*, because chips labels only a 600 MHz capture
Octane2. The model uses revision D, the lower, for ``PM20`` and revision B
for ``PM20360MHZ``. With two processors and a ``PM10`` record the stock PROM fails its CPU board NIC diagnostic, and with
``PM20`` it passes, observed on the model only. The socket numbering, the
shipped pairings, the reset mode word for each processor and board
requirements stay *unknown*. The model fits the product's processor twice
with the same clock and cache, an *approximation*.

G12. **Coherence obligations between two processors.** Whether HEART keeps the
two processors coherent (duplicate tags, interventions) only under CCA 5,
what happens to CCA 3 shared data on hardware, and how ``HM_IO_COH_EN``
(mode bit 14) behaves with two processors. The model cannot show
non-coherence; the answer fixes what the manual page states as the limit.

Status: Partly closed. IRIX and Linux use the exclusive-on-write attribute on
two processors and nothing sets mode bit 14, a *software expectation*.
Hardware behaviour under attribute 3 is *unknown*. The model is coherent
whatever the attribute, an *approximation* with no discriminating test.

G13. **Reset scope.** Whether mode bit 22 (soft reset) and bit 23 (cold reset)
reset both processors, and whether either processor can be reset alone.

Status: Partly closed. Mode bit 22 resets the whole system, a *software
expectation*. Bit 23 and resetting one processor alone are *unknown*. The
model resets both together, an *approximation*.

G14. **Windows NT on a two-processor IP30.** What NT's IP30 platform layer, or
the little-endian firmware that loads it, expects for starting the second
processor and for inter-processor interrupts: the MPCONF protocol of G-E9,
something else, or a processor already parked by that firmware. Decides how
``x-cpu-byte-order`` and ``x-restart-entry`` treat processor 1; today both
processors restart at the same entry.

Status: Partly closed, rating pending. NT pins nothing. Its firmware parks
processors with a nonzero ID itself and uses HEART IPI bits 46 to 49 through
``0x10020`` and ``0x10028``. NT needs only a correct per-processor ID, a
per-processor pending view and per-processor interrupt lines, which the
model gives. This reading arrived without a source citation, so it is not on the
manual pages until it has one and a rating.

G15. **Request limits.** What mode bits 59:57 (maximum processor requests)
mean with two processors. The model stores them; listed only so no limit is
invented.

Status: Open, *unknown*: no known program writes mode bits 59:57. The model
stores them with no effect.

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
  drives all twenty lines, so a restarted processor sees its pending levels.
- **Approximations stacking.** Status bits, disable semantics and masked
  pending are each unknown; a guest booting does not prove any of them. Each
  needs its own rating and discriminating test on the manual page.
