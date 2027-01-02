.. SPDX-License-Identifier: BSD-3-Clause

.. _altix350:

Altix 350
=========

The ``altix350`` machine models an SGI Altix 350 node: a SHub 1, one or two
Itanium 2 (Madison) processors, and the IO9 base I/O card, with a PIC, an
IOC4 (serial port, IDE channel, time-of-day chip), a QLogic ISP12160 SCSI
adapter and an optional BCM5701 Ethernet adapter. The processor executes the
unmodified SGI PROM image from its reset entry. The PROM prints its console
text through the L1 controller to the first serial port, tests memory and the
processor, and reaches its EFI shell. A Linux kernel booted from there
reaches a login prompt: in our runs a Debian 7 (wheezy) userland on Debian's
3.14 kernel, with an ISP12160 disk, did so at ``-smp 1`` and ``-smp 2``. The
stock 7.11 installer kernel (3.2.78) does not work on this model. The machine
supplies no PAL, SAL, EFI or boot tables and does not change the processor's
reset entry.

Behaviour that no source describes is an *approximation* or *inferred*, and
the table near the end of the page lists each one with its evidence.
Whether other guest kernels work is not claimed.

Sources
-------

The chips repository's firmware qualification
(``software/firmware/snprom/images.md``) identifies the image, its
flash placement and the early RAM accesses. It covers the firmware's
accesses, not undocumented SHub reset values or read/write semantics. The
chips repository's SN2 address map (``platforms/sn2/address-map.md``) and
SHub description (``devices/shub/README.md``) distinguish public Linux
definitions from unknown hardware behavior. The reads of a real Altix 350
quoted on these pages are inferred: their owner has not published them and chips
holds none of the output (``platforms/sn2/altix-350.md`` at ``87bcf9ec7``).

A chips page cited without a commit of its own is as of ``7e7f3d68caf9``, except
``software/firmware/snprom/efi-qlogic.md``, which is as of ``a5d52987``.

Machine and firmware
--------------------

An IP57 node board carries one SHub and one or two Itanium 2 processors
(*established*: SGI 007-4660-001, printed pp. 100 and 104). The model takes
one or two (``-smp 1`` or ``-smp 2``); with two, each runs on its own host
thread (``-accel tcg,thread=multi``). The actual product also requires a
PIC riser, a base I/O card and an L1 controller (the guide names the IO9 card
with its IOC4 and the PIC on pp. 104--105). The PIC is present, linked to the
SHub with its crossbow in small windows 0 and 15, using the shared PIC model's
Bedrock-compatible profile. Whether that profile's Origin 350 quirks apply to the Altix riser is
*unknown*, so only the PROM's crossbow reads, an
interrupt round trip and a bus master's DMA are tested.

An Altix 350 came with either of two base I/O cards, the IO9 or the IO10. The
model has the IO9, which the guide names and which carries an ISP12160 SCSI
adapter at device 3. The Altix 350 whose registers these pages quote has the
IO10: its PROM prints ``IO10 card
detected`` and Linux lists an IOC4 (``10a9:100a``) at device 1, a VIA USB
controller (``1106:3038`` and ``1106:3104``) at 2, a Vitesse VSC7174 SATA
controller (``1725:7174``) at 3 and a BCM5701 (``14e4:1645``) at 4 (*inferred*).
A Prism's base module has one too. Linux's IOC4 driver tells the cards apart by
the device in slot 3 (*software expectation*, ``ioc4_variant()``). The IO10 is
not modelled.

The base I/O card is modelled as far as the firmware needs: head 0 carries the
IOC4 at PCI device 1 and a QLogic ISP12160 SCSI adapter at device 3, the
windows the firmware scans for them. The other slots of both heads are empty.
The ISP's two buses are ``scsi.0`` and ``scsi.1``, and a disk goes on one with
``-device scsi-hd,drive=...,bus=scsi.0,scsi-id=1``. The EFI shell booted from a
disk at id 1 and at id 3 and listed a CD-ROM at id 2 (in a model run). The EFI
driver sets the adapter's initiator ID to 0 on both buses, a default of its own
with no table, variable or NVRAM read behind it (*software expectation*, chips
``software/firmware/snprom/efi-qlogic.md`` section 4, ``a5d52987``). The model
accepts that command, and refuses a disk at id 0 with an error; a disk with no
``scsi-id`` takes the lowest free id from 1 up (qtests). The launcher offers ids
1 to 15 and boots from 1.

The qualified input is the unmodified 6,291,456-byte image
:src:`snprom-10.54-shub1` (build 70399, SAL 5.04). Its SHA256 is
``51ccf9ad830b85ee6c88d6d73d2512322a86454e63db51c57454679283a34617``.
Product compatibility is vendor intent, not boot proof. No firmware bytes
are distributed with QEMU. The image of SAL 4.56, SHA256
``d2f1d33f3149e8226aee9548b3b22fa73c04582cbeccd6ed0f2e4165f57bd9da``, which the
real Altix 350 these pages quote runs, also reaches the EFI shell here and on
the Altix 330, the Altix 3300 and the Prism (in a model run).

The model requires exactly 2 GiB of RAM. It rejects direct kernel loading.
Firmware comes from ``-bios`` or a bound ``node0-flash`` (below). A ``-bios``
file that is missing or not 6 MiB is a fatal error; image identity remains the
caller's responsibility.

With neither, the machine refuses to start, except under qtest, as on the SN
machines. The generic tests create every machine bare, so a qtest may start
with the flash erased (all ones) and no code loaded. Nothing runs from it,
and whether it matches a real board with an empty flash is *unknown*.

The SHub's 8 MiB PROM flash is RAM-backed by default: it starts erased (all
ones) with the firmware image copied in at offset ``0x200000``, and what the
firmware writes is lost when QEMU exits. Two options back it with an 8 MiB
file instead, so the firmware's changes persist. Neither copies the image into
the file, which is used as it is.

``-drive if=pflash,format=raw,file=...`` is the hand-run form. Outside qtest
it still requires ``-bios``, which the machine reads and checks but does not
use. Under qtest the drive alone is enough.

``node0-flash=NODE`` is the catalogue's store, as on the other SGI machines:
``NODE`` names a block node of exactly 8 MiB (``query-sgi-machines`` lists the
store, and ``qemu-sgi-machine-init`` creates it with the firmware and the
variable area built in). The machine boots from it with no ``-bios``, and
refuses ``-bios`` beside it, because the bound flash already holds the PROM.
It also refuses ``node0-flash`` together with ``-drive if=pflash``, and a node
of any other size. A launcher binds it with ``-M altix350,node0-flash=node0-flash
-blockdev driver=raw,node-name=node0-flash,file.driver=file,file.filename=...``.

A flash file therefore needs the firmware and the PROM's variable area built
into it. The PROM keeps its variables, such as ``NoACPIIO``, in the 2 MiB
below the firmware. The layout is *inferred* from the PROM's reader (the
chips repository's ``software/firmware/snprom/efi-boot.md``, commit
``efef3fe93b11``), not measured; the text marks what single model runs showed: two
64 KiB blocks, at ``0`` and ``0x10000``, each with a 0x100-byte header, and
the block with the higher generation word is active. The header is 16 erased
bytes, the magic ``IOLP`` at ``0x10``, the version word ``1`` at ``0x14`` and
a generation word at ``0x18``, then erased bytes. The records are fixed
64-byte entries from ``0x100`` to the end of the block. Byte 0 has the type
in its low nibble (1 is a live variable, ``0xf`` ends the log), bytes 1 to 14
hold the name, at most 14 characters and a NUL, and bytes ``0x10`` to
``0x3f`` the value, at most 47 characters and a NUL, with every other byte
erased. There is no checksum and no length field. The blank image
is the firmware at ``0x200000``, block 0 with the generation left erased and
the variables in order from ``0x100``, and every other byte ``0xff``. The
``sgi_altix350_initial_flash`` function in ``hw/mips/sgi/initial-flash.c``
builds exactly this, and ``qemu-sgi-machine-init`` uses it for ``node0-flash``,
with each ``--prom-variable`` as a record. An image the tool builds is not what
the unbacked machine holds: that one leaves the variable area erased. EFI boot
entries are in a separate EFI store that this image does not hold.

The EFI variable store at ``0x100000`` to ``0x1fffff`` is rewritten on every
boot, so a persistent flash, bound or ``-drive``, changes under every plain
boot (in a model run, see below). Keep a copy of the file to start from the same
state again.

On the model, with a stock PROM and an image built that way holding
``NoACPIIO=1``, the DSDT that the XSDT reaches has zero bytes where the AML
starts, after its 36-byte header (in a model run). The same image without the
record has the AML there, which opens a ``\_SB`` scope (in a model run). So the
PROM took the record from block 0 with the generation erased and block 1
erased (in a model run). The PROM leaves block 0 unchanged during a run to the EFI
shell (in a model run) and writes about 700 bytes elsewhere between ``0x100000``
and ``0x1f0000``, which are *unknown*. The console showed no ``NoACPIIO``
message at the shell. What would settle the layout on real hardware is a
capture of a real flash's variable area.

.. _altix350-variable-first-record:

The first record's slot is the open question. At the EFI shell, ``pod``
reaches the PROM's POD prompt (in a model run), where ``setenv NoACPIIO "1"``,
with the value quoted, makes the PROM write the record itself and takes effect
on the next boot (in a model run). On a flash holding only the header, that record
landed at ``0x140`` and left ``0x100`` erased, and a later ``setenv`` of
``Verbose`` went to ``0x180`` (in a model run: stock PROM,
SHub 1 image of snprom 10.54, SAL 5.04, one run each). The PROM does read
a record built at ``0x100``: ``printenv`` lists it and the console omits the
``SAL ACPI`` generation messages, as for the record at ``0x140`` (in a model run,
one run each), so an erased slot 0 does not end its search, which the ``0xf``
end-of-log reading did not predict. Changing ``NoACPIIO`` from ``1`` to ``0``
rewrote the value in place at ``0x100``, and changing it from ``0`` to ``2``
set the old record's type byte to ``0`` and appended the new record at
``0x140`` (in a model run, one run). Why the first write skips ``0x100`` is
*unknown*, and the builder keeps ``0x100``. Whether the PROM appends correctly
after two builder-made records is untested (*unknown*).

The firmware's console text goes through the L1 controller to the first
``-serial`` device, so ``-serial stdio`` shows the PROM's messages, and typed characters go back
through the L1 as console input (*inferred* frame format).

Address map
-----------

The machine builds one :ref:`SN2 node <altix350-sn2-node>` at
``/machine/node0`` and adds the IO9 riser to it. The node owns the SHub
(``/machine/node0/shub``), the junk-bus UART (``/machine/node0/uart``), the
processors (``/machine/node0/cpu0`` and ``cpu1``), the flash and the address
views. The L1 (``/machine/node0-l1``) and the riser's PIC (``/machine/pic``) stay
children of the machine. The table is the processors' view of the node.

======================= ===================== ====================================
Physical start          Size                  Model backing
======================= ===================== ====================================
``0``                   2 GiB                 RAM
``0x100000000``         28 GiB                Compatibility hole: loads read 0, stores refused
``0x800000000``         32 GiB                SHub 1 global MMR, moves with NASID
``0x3000000000``        2 GiB                 RAM again, cacheable space, at the SHub's NASID (0 from reset)
``0x10000000000``       2 GiB                 RAM again, local memory (space id 4)
``0x8000000000``        32 GiB                SHub 1 local MMR (:ref:`sgi-shub`)
``0xffa00000``          6 MiB                 Top 6 MiB of the PROM flash
``0x6ff800000``         8 MiB                 Read-only alias of the PROM flash
======================= ===================== ====================================

Flash placement is a *software expectation*: the qualified image's FIT
pointer at ``0xffffffe0`` names ``0xffa00000``, and its component addresses
lie in this window. A 2.6.5 kernel reads the FIT pointer through the alias at
``0x6ff800000`` (see :ref:`sgi-shub`), which is *inferred* to ignore bit 32.
The reset window reads the flash's array bytes whatever state the chip is in,
and a CPU write to it is refused. A write to the ``0x6ff800000`` alias is
refused, because what it does is not known.

The ``0x10000000000`` alias is the address-space-0 local-memory form
(space id 4 in the node field, any NASID). The SAL shadow copy of the firmware
image stores through it. That it is the same memory as the low and cacheable
forms is *inferred* from SGI's Linux v5.3 SN2 header wording, not stated by
it.

RAM from reset is an *approximation*, not a memory-controller reset claim.
SAL 5.04 at ``0xffa1de00`` uses a table at ``0x1000000`` before memory
initialization. Ordinary RAM preserves those stores without replacing the
firmware's table builder. It does not qualify DRAM training or cache-only
execution before training.

The processor owns interpretation of the IA-64 physical uncached attribute
(bit 63). The machine maps physical addresses, not virtual region aliases.

Inferred native reset diagnostic
--------------------------------

Madison starts at physical ``0xffffffb0`` in IA-64 mode for a bounded stock
PROM diagnostic. This is *inferred*, not an established Madison reset
contract. Intel patent US7305544B2 gives that IPF vector as an example; a
published Merced ITP trace and the common Intel/SGI PAL_A vector layout
support it. The source analysis is the chips repository's
``software/firmware/snprom/boot-sequence.md``. Intel 245318-002 section
11.1.6 identifies ``0xfffffff0`` as IA-32 reset code, not this native entry.

The supplied image's vector branches to ``0xffff83a0``. Its prefix writes
MSR 212 = 0 and MSR 1225 = 4, then executes ``br.ia`` (*established* as code;
chips ``devices/montecito/README.md`` at ``cb8d48c075e5``). Every CPU type
takes both writes, and whether a family 0x20 part implements either register is
*unknown*. MSR 212's effect is unknown and MSR 1225 is kept as storage (see
below). Each CPU stores MSR indices 0 to
2047. The model stores other unknown MSR writes; unknown reads return the last
value written, or zero. An index of 2048 or more reads zero and drops the
write: the PAL executes a ``mov`` with index ``0xf80001`` and goes on (PAL_B
5.73 near ``0xfff01370``), and raising Reserved Register/Field for it stalls the
stock PROM at "Switching to RAM and testing CPU" (in a model run, ``-smp 1`` and
``-smp 2``). Which indices a Madison implements is *unknown*. Every
unimplemented access is logged under ``-d unimp`` with the PC and value, and the
``ia64_unimplemented_msr`` trace event records every access, with the value a
read returned. The PROM reads MSR 1536 and MSR 1715 and branches on them
(PAL 520's size check and the PAL_B version check). Their reset values are
*unknown*, so those reads return zero until written and show in the trace,
except for MSR 1536 bits 59:48 (see "MSR 1536 L3 ways"). This is a
diagnostic approximation, not implemented MSR hardware or firmware
acceptance. The image check returns a result only by verifying the signature (see below), and there is no shortcut to ``0xffffff70`` or
SALE_ENTRY. The initial zeroed register/PSR defaults remain unqualified
reset-state assumptions, not the PAL exit state specified for SAL.

Inferred br.ia service
----------------------

The PROM writes MSR 1225 with 4 and then executes ``br.ia`` with a data
address as its target. The chips repository's
``software/firmware/snprom/boot-sequence.md`` and
``software/firmware/snprom/pal-msrs.md`` read that
as a call into resident processor code, not an IA-32 switch, and the SDM
describes PAL authentication as a PAL procedure, not a ``br.ia`` entry. The reading follows Intel patent US 6,542,981 only
partly: the patent uses two branch registers, while the generic PAL_A sites
use one and a general register (``r5``) that looks like a selector. All of
this is *inferred*.

While MSR 1225 is 4, the model keeps the MSR as plain storage and treats
``br.ia`` as a service call. With ``r2`` zero it resumes at the next
bundle, which is what the chips repository's reset-site notes ask of a
model and what the two no-image sites need (``b0`` is the next bundle there). With a
nonzero ``r2`` and ``r5`` other than 0 or 1 it checkstops the CPU (see
Unsupported accesses) and logs the site. The ``r5`` 0 case is described below.

With ``r5`` 1 and an image address in ``r2`` the model checks the image, as
the PAL_A image check at ``0xffff8720`` asks (*inferred*, matching the
notes in the chips repository's
``software/firmware/snprom/pal-authentication.md``). The check is a
DSA signature (1024-bit modulus, 160-bit order, SHA-1) over a component of ``r3`` times 16
bytes. The digest covers bytes 16 up to the last 64. The last 48 bytes hold
``r`` and ``w`` (``w`` is ``s`` inverted modulo ``q``), each little-endian in
24 bytes. The digest does not cover bytes 0 to 15 or the 16 bytes before the
signature, so changes there are not detected.

The key is the one in the image's own generic PAL_A: ``p``, ``g`` and ``y``
at ``0xffffa1d0`` and ``q`` at ``0xffffa350``, which the model reads from
guest memory. The CPU property ``pal-auth-key-addr`` holds the address of that
block (``q`` follows ``p``, ``g`` and ``y`` at +384), the machine sets it to
``0xffffa1d0``, and with the default of 0 every image check fails with ``r1``
1 and a ``-d unimp`` line. Because the key comes from the guest, a degenerate key (for
example ``g`` and ``y`` both 1) accepts any image. The key and algorithm
come from verifying the stock image's six PAL components, not from any
statement about the processor, and whether the microcode behind this
``br.ia`` runs the same check with the same key is *unknown*.

``r1`` is 0 when the signature verifies and 1 otherwise, then execution
continues at ``b0``, where the PROM's caller tests ``r1``. The error code
the processor returns on failure is *unknown*. A rejection logs a warning
that says whether the size, the memory reads or the signature failed. The
verdict, digest and size are traced as ``ia64_br_ia_image_check``. Sizes
are limited: ``r3`` times 16 must exceed 80 bytes (``r3`` of 5 or less is
rejected) and must not exceed 1 MiB, and ``r3`` is range-checked before the
multiply so a huge value cannot wrap into a valid size.

The PROM's family ``0x20`` PAL_A images (Montecito and Montvale, PAL 7.46 and
1.08) end in a 256-byte signature of unknown scheme, hashed range and key, and
the DSA rule above does not verify them. On a Montecito-class CPU type the
model therefore returns ``r1`` 0 for any image whose header family byte (image
offset ``0x17``) is ``0x20``, without looking at the signature, and logs it
once. This is an *approximation*: a corrupted family ``0x20`` image is accepted
too, and the check is only as good as that one byte. Madison CPU types, and
every image without that family byte, are verified as above. Evidence: chips
``software/firmware/snprom/itanium-family-0x20.md``; the call and its return
convention are read in the code, the scheme is *unknown*.

PAL_B calls ``br.ia`` with ``r5`` 0, a nonzero ``r2`` that points at a table
in PAL_B, ``r3`` 1 and ``r1`` preset to ``0x99`` (the chips notes read this
as a table load for the processor, not authentication). The table load is *not
modelled*. The model resumes at ``b0`` with ``r1`` set to 0, which the firmware reads as loaded, and writes no
MSR and applies nothing. The model stands for a processor that accepts a
valid table. This is an *approximation*: whether the load succeeds on hardware and what it changes is *unknown*. The
call is traced as ``ia64_br_ia_service`` with "table load reported done" and
logged once.

Any other MSR 1225 value would be the architectural IA-32 transition, which
is not modelled, so it checkstops the CPU, as does any image call with ``r5``
other than 0 or 1. The architectural checks come first in all cases: Illegal
Operation when ``ar.bspstore`` differs from ``ar.bsp``, and Disabled
Instruction Set Transition when ``psr.di`` is set.

Reserved instruction words
--------------------------

The PROM's PAL executes two words the SDM leaves reserved, an M-unit slot
``0x108000000`` and a B-unit slot ``0x48000000``, in the processor-specific
PAL_A and in PAL_B, after ``srlz`` and writes to MSR 1544 to 1547 (the chips
repository's ``software/firmware/snprom/pal-instructions.md``). The architecture raises
Illegal Operation for them, and the firmware completes them, so the real
Itanium 2 must do something else. What is *unknown*. Any other reserved word
faults.

Both words are an *approximation* in the firmware components. The M word
runs as described below and the B word returns from interruption: the
model loads PSR from ``cr.ipsr`` (which sets the slot from ``ipsr.ri``) and
IP from ``cr.iip``, and treats ``cr.ifs.v`` as clear so the frame stays. That
is *inferred*: the chips notes find 12 PAL_B sites, each ending a block, three
of them straight after writes of ``cr.iip`` and ``cr.ipsr``, so falling
through would run into the next routine or into filler. The stock PROM boot to
the EFI shell at ``-smp 1`` and ``-smp 2`` reaches none of the 12 sites. Both
words run, with no fault, on a CPU whose ``cpuid[3]`` has family 0x1f, at
privilege level 0 with qp 0, wherever they are fetched (*approximation*). The
PROM runs the same words from its RAM copy of the PAL at an address the SAL
picks, so no fetch address says whether the code is Madison firmware: a
translation block is keyed by RAM page, and the machine maps RAM at three
addresses and the flash at two. On another family, above privilege level 0 or
with a predicated slot the words take Illegal Operation. In a throwaway build
with no address test, the stock PROM to its last point of progress and the SLES
9 SP3 sn2 kernel to a shell, at ``-smp 1`` and ``-smp 2``, ran 86 reserved-word
sites per CPU, all at privilege level 0, and returned a modelled cache-array
line to a load 634 times per CPU, all from firmware code. A Debian 7 kernel and
a compiler run were not covered.

Only one site has grounded context: ``0xfffca400`` in PAL_A 5.37, the first
on its entry path (after the write of MSR 1546 at ``0xfffca3f0``), read in
the chips repository's ``software/firmware/snprom/pal-instructions.md``.
Every other site is an *approximation* from the same shape, a command write,
``srlz.d`` and the slot, and may be wrong. PAL_B sites follow the same
rule, and some PAL_B code polls status registers that this model completes
as a labelled approximation (below).

Limits: the chips notes grade the M word's no-op reading *inferred*, not
established. The M word
has no register operand and nothing after it tests a result from it, but the
encoding is reserved, so hardware may give it a side effect, and the code
reads status MSR 1608 to 1612 afterwards, where a non-zero value takes the
error exit on hardware. The model reads those MSRs as zero under the
diagnostic MSR policy. The hardware effect is *unknown*. Sites whose
context was not read follow the same rule and may be wrong.

A third word is an *approximation* in the same way, with the same conditions: opcode 1,
``x3`` 0, ``x6`` 0x36 in an M slot with ``r3`` set and ``r1``, ``r2`` and
``qp`` zero (``0x21b1c00000`` with ``r3`` = 28 is the first one the firmware
reaches). Table 4-45 of the SDM (vol 3) marks that cell reserved, so the
architecture raises Illegal Operation for it, and the firmware executes it
anyway. It sits next to ``fc`` (``x6`` 0x30). The PAL images contain it in three copies, in a loop that
steps an address 128 bytes at a time between an MSR 1546 command write and
a bound check, and the RAM copy of the PAL code (``0x1000000``) runs it
too. The reading is a cache-line operation on the address in ``r3``, which
has nothing to do in a model without caches. It is *inferred* from the
operand shape and the loop, and its hardware effect is *unknown*. Any other
operand setting of that cell faults.

MSR 1632 to 1635 are written by the firmware and read by no image. On Madison
types the model accepts those writes, traces them and keeps no value
(*inferred* harmless; function unknown). A scan of PAL_B 9.68 and 1.14 finds no
constant-index access to them, and finds them in the Madison PAL_B 5.73 and
2.25 (*established* as the scan's result; 330 computed-index accesses per image
stay unresolved, so that the family 0x20 PAL never uses them is *inferred*). The
Montecito-class types keep them as plain storage (chips
``devices/montecito/README.md`` at ``cb8d48c075e5``).

MSR 1212 completion
-------------------

After a write to MSR 1546 whose top 16 bits are ``0x9021``, reads of MSR 1212
return bit 14 set until MSR 1212 is next written. This is an *approximation*:
no source describes the command or the bit. The
``ia64_msr_estimated_completion`` trace event records each read it changes.
For a CPU whose ``cpuid[3]`` revision byte is 4 to 8 (0 reads as 1; the
Madison model is 5) the model also stands for a processor that passes
the PAL's built-in known-answer test: MSR 1212 bits 13:0 read ``0x317c`` and
MSR 1226 reads ``0x82518167826f836c`` until MSR 1212 is next written. The
constants are the ones the PAL compares against (the same for these revisions in the PAL_B 7.79,
5.73 and 2.25 images, which hold them only inside that compare); what the
registers hold on hardware is *unknown*. This makes the self-test pass by
construction, so it is the first approximation to revisit. Other revisions get only
bit 14.

ALAT
----

The PAL's CPU test (PAL_B 5.73, test at ``0xffef9160``) allocates 32 entries
with ``ld8.a``, checks them with ``chk.a.nc`` and ``ld.c``, and expects stores,
``invala`` and ``invala.e`` to remove them. The CPU keeps a table of 32
entries keyed by register, physical range and the RAM the range is in. A
lookup fails when a store overlaps the entry, ``invala`` or ``invala.e``
removed it, or another vCPU stored to the entry's memory since it was made;
with one vCPU only the first three apply. Each vCPU logs the RAM address of
its last 1024 stores, before the store, and another vCPU drops only the entries
those stores overlap. A store whose page would not map when it starts (the
PAL's CPU test makes translated stores that fault) is logged as changing no
entry; if it faults, or restarts under icount, that slot stays and only the
local ALAT is cleared. The probe uses the store's own MMU index, the RSE's for
a spill, which a qtest pins for psr.rt set with psr.dt clear. Psr.dt set with
psr.rt clear is *inferred* to work the same way and is not run. The log
treats three stores as it should not (*approximation* each): one that crosses
a page and faults on the second, or one of cmpxchg, xchg and fetchadd that
needs read permission the first probe did not check, faults after a good
probe and is logged with its range, so a peer drops an entry for nothing; and
a translation another CPU installs between a failed probe and the store lets
a completed store stand as no change. A guest run where one of them decides the
result would settle each. A debugger watchpoint stops after
the access, so a store it stops may already have written before the abort
runs (debugging only). The SDM says RSE spills cause no ALAT entry removal
(Vol. 1, 4.4.5.3.2, p. 1:67), yet the model logs them as it does other
stores, so a peer's entry on a spilled address is dropped (*approximation*,
on the safe side). A store whose range is unknown drops the whole table,
which the SDM allows. If the log lapped before it was read, the reader drops
the entries in each 16 MiB granule of RAM (address modulo 64 GiB) the writer
stored to since: the log keeps, for each granule, the number of the last store
to it, so a reader any distance behind learns the same. A store with an unknown
range counts for every granule, so a lap whose window holds one, in flight or
done, drops the whole table. The SDM allows dropping any entry; the granule is
the model's own choice (*approximation*). The cost per store of the granule
update has not been measured.

The PAL's test needs its entries to survive the stores other processors make
elsewhere, however many (*software expectation*). An earlier version of the log
kept 63 masks of 1024 stores each and dropped the whole table past that. With
more vCPUs than host processors a vCPU can lose its host processor for longer:
in the 16-module boots below the other vCPUs were 64,415 to 435,239 stores ahead
when the test read the log, the test failed, and the PROM parked that processor
(in a model run). A lookup that always failed would be allowed by the SDM (Vol. 1,
4.4.5.3) but not by the PAL's test. The CPU is unmigratable, so entries are
never carried.

A store by the same vCPU is compared with an entry on bits 19:0 of the
physical address, so a store a multiple of 1 MiB away also removes it
(*established*, Itanium 2 reference manual 5.1). A store by another vCPU is
compared by the RAM it hit, at full width, because a view-relative physical
address means nothing to another node's vCPU: before the firmware numbers the
nodes they share a NASID and each puts its own RAM at the same view address
(in the model's boots). That other processors' stores to the same
memory remove an overlapping entry, and that an implementation may remove any
entry at any time, is *established* (SDM Vol. 1, 4.4.5.3.2, p. 1:67). The
full-width compare is an *approximation*: the model makes fewer false
conflicts than the 20-bit compare allows (Itanium 2 reference manual Table 5-1:
false conflicts are possible), which no guest can rely on. Whether silicon
compares stores snooped from another processor on 20 bits is *inferred* not to
be so: the manual describes the local store pipeline, and the snoop path is
*unknown*. A store by another vCPU to something other than RAM changes no
entry (*approximation*: no entry holds a device register's line), and an entry
not on RAM is lost to any other vCPU's RAM store. The RAM address of a store
is the host pointer's; where a plugin's memory callbacks hide the pointer the
CPU's view is asked instead, which is *inferred* to give the same address: no
qtest loads a plugin, and one run with memory callbacks would settle it. A
store that crosses a page is logged as the bytes after its first byte in RAM
(*approximation*): if the second page is on RAM that is not next to the first,
or on a device, and the store completes, a peer's entry on that page is kept.
A guest store across two such pages would show it. The cost per store of this
log has not been measured. The
manual's cross-check that a store within two cycles of a check compares only
12 bits depends on cycle counts and is not modelled. A new
entry takes the entry of the same register, else the first invalid one
(*established*, 5.1.1), else a valid one chosen round robin. The manual calls
the last step "approximately FIFO" with pointers tied to the two memory ports
and gives no advance rule, so the single round-robin pointer is an
*approximation*.

``fc`` removes a line from the issuing vCPU's ALAT only: it never reaches the
ALAT of another vCPU. The SDM has ``fc`` broadcast throughout the coherence
domain, so other processors lose the line (Vol. 3, ``fc``), and lists a
cache-line removal other processors can see among the events that invalidate
entries (Vol. 1, 4.4.5.3.2, item 3). The model's omission is therefore a missed
invalidation (*established* from the SDM); whether the PAL or any guest we run
depends on it is *unknown*. It is not modelled until a guest needs it.

Itanium 2 performance monitor registers
---------------------------------------

The PAL's register test (PAL_B 5.73 at ``0xffefdc80``) writes one pattern to
PMC0 to PMC15 and PMD0 to PMD17 and reads each back, and a second check writes
small values and reads them back. The Madison model keeps the bits that test
expects: PMC0 ``0xf1``; PMC1 to PMC3 read zero and ignore writes; PMC4
``0x0fffff7f`` and PMC5 to PMC7 ``0x0f7fff7f``; PMC8 ``0xffffffff3fffffff``
and PMC9 ``0xffffffff3ffffffc``; PMC11 ``0x3ffffff``; PMC12 ``0xffcf``;
PMC10 and PMC13 to PMC15 keep every bit. PMD1 keeps 13 bits, PMD3 16 and
PMD16 36; PMD4 to PMD7 are 47-bit counters whose bits 63:47 read as copies of
bit 46; the other PMDs keep every bit. No counter counts: the registers hold
what was written, which is all the PAL's checks need.

Where the Itanium 2 Processor Reference Manual (Intel document 251110-003, chapter 10)
differs, the model follows the PAL. PMC4 to PMC7 (Figure 10-11), PMC9 bits 1:0,
PMC12 (Figure 10-22) and PMC11 agree with the manual. The conflicts are PMD4
to PMD7, where the manual has a separate overflow bit 47 and sign bits
63:48; PMC8 and PMC9, where bit 32 reads back although the manual lists bits
32:30 as reserved; and PMC13 to PMC15, which read back in fields the manual
calls reserved. PAL 5.73 shipped and ran on real Madison parts, so these are
software expectations of that PAL; the manual probably describes an earlier
revision (*inferred*). The PMD1, PMD3 and PMD16 widths are not in the manual.

Cache-array port
----------------

PAL_TEST_PROC's cache-array tests (PAL_B 5.73, sub-tests ``0xfff00b30``,
``0xfff02b00``, ``0xfff015b0``) drive the Madison caches' array debug port.
The model implements the smallest port they need and nothing else, on a
Madison CPU model. It is an *approximation*: nothing public describes the
port, and the layout below is read from a disassembly of the PAL image (Ghidra), so
it rests on one firmware image.

The reserved M word ``0x108000000`` runs the command last written to MSR 1546:
bit 63 set, bits 60:58 the type (2 read, 3 write, *inferred*), bits 57:53 the
array (8 data, 9 check bits, 10 tag). MSR 1544 names the line
(``addr[14:7] | addr[17:15] << 8``). MSR 1600 to 1627 (``0x640`` to ``0x643``,
``0x648`` to ``0x64b``, ``0x650`` to ``0x653``, ``0x658`` to ``0x65b``) are
the 16 dword staging words, one per dword of the 128-byte line, and the
commands move them to and from the line's arrays. A data write stores the
dwords and their check bits: the Hsiao (39, 32) code per 32-bit half, check
bit *i* the parity of the half ANDed with column *i* (``0x0003c3ff``,
``0x12c87c0f``, ``0x25549c71``, ``0x49a42592``, ``0x8e392aa4``,
``0xf03e1348``, ``0xffc3c000``), placed in bits 19:13 (low half) and 51:45
(high half). Writing array 9 stages an injection: the first four words, XORed
into the check bits of every dword whose index matches their position modulo 4
at the next data write, until array 9 is written with zeros.

The tag array takes its word from the first staging word: the tag
``addr[49:15]`` bit-reversed in bits 34:0, the valid bit in bit 35, four parity
bits in 39:36 and the state in 43:40. A tag read puts the tag, not reversed, in
bits 53:19 of MSR 1545, the state in bits 3:0, the four parity bits as stored
in bits 8:5 (the model computes none) and the set's replacement mask in bits
16:9. The valid bit is held but not read back, as nothing known places it.
Index bits 15:13 are ignored: the PAL writes a line with them clear and reads
it back with them equal to the column in bits 10:8, so a line is keyed by its
set (bits 7:0) and column.

A doubleword load that hits a line (data written through the array, matching
tag, valid bit set, any column of its set) returns the line's data and not
RAM's, which is what the PAL checks in sub-test 5 (``0xfff01cf0``). A store
that hits a line copies the stored dword from RAM into it with fresh check
bits, sets its state to 7 and sets its column in the set's replacement mask,
which starts over at zero once all eight columns are set. The PAL writes MSR
1552 bit 4 at the start of each sub-test, and the model clears every
replacement mask on that write. All of this is read from sub-test 8
(``0xfff04730``) and rests on one firmware image and the PAL's own reading of
the fields.

``fc`` drops the data of every line it hits on the executing CPU, in every
column or way that holds the tag, in the first-level arrays here and the
second-level ones below, so later loads read RAM; the tag and state stay
(*approximation*; the table below has the limits). The Itanium SDM (Rev. 2.3,
Vol. 3, ``fc``, page 3:61) has ``fc`` invalidate the line from all levels of
the processor cache hierarchy, broadcast that through the coherence domain and
write an inconsistent line to memory first (*established*). It leaves ``fc.i``
free either way (not required to invalidate or write back the line, but may);
the model's choice, that ``fc.i`` does not drop a modelled line, is an
*approximation*. That the modelled lines are a level
``fc`` reaches is *inferred*: the PAL's self-test arrays are test structures,
not a documented cache level. Without the drop, a line left by the PAL's
self-test keeps answering loads with test data after a loader has written the
memory under it, since the model's lines see neither DMA nor virtual-mode
stores.

A tag is *bad* when it is valid and its four stored parity bits differ from
the parity of its fields: bit *i* covers tag bits 7:0, 16:8, 25:17 and 34:26
for *i* = 0 to 3, and bit 0 also covers the valid bit. Any load or store to a
set (``addr[14:7]``) that holds a bad tag stores ``0x4005`` in MSR 1509, which
is what sub-test 6 (``0xfff03e80``) expects once it has flipped a parity bit.
The bad tag need not be the accessed address's own: the PAL writes it at a
different index column (bits 10:8) than the line it then loads, so the model
checks every tag of the set. Which of MSR 1509 to 1512 reports it, what
the log's bits mean, and whether MSR 1504 must enable the check are not
known: the model logs always, in MSR 1509.

The PAL's second cache group (group 11, ``0xfff04ff0``) drives arrays 4 (data)
and 6 (tag) through the same MSR 1544 and 1546 port, with the commands read from
the PAL's disassembly. MSR 1544 holds the set (address bits 17:7) and the
way (bits 15:11). A line is 128 bytes in four 32-byte granules, each with a
10-bit check code over its four dwords (ten masks per dword, from the PAL).
Staging MSRs 1600 to 1627 hold the dwords, and MSR ``1604 + 8 * g`` the check
word of granule *g*. The commands (bits 63 and 60:58 as above) are:

* ``0x88800052c0000000`` reads a line and its check words, and
  ``0x88880052c0000000`` does the same (what bit 51 changes on a read is not
  known);
* ``0x8c980052c0000000`` writes the data with generated check words, and
  ``0x8c880052c0000000`` writes them as found in the check registers, which
  is how the PAL injects an error;
* ``0x8cc0001800000000`` writes the tag from MSR 1545 (tag ``addr[49:18]`` at
  bits 53:22, 12 extra bits at 21:10, a 7-bit code at 9:3, the state at 2:0)
  and MSR 1547 (the high extra bits), and ``0x88c0001800000000`` reads it.

A doubleword load that hits a line (data written, state not zero, tag equal)
returns the line's data. If its granule's stored code differs from the code of
its data, the load stores ``0x080a2000`` in MSR 1558 for one differing bit and
``0x080b2000`` for more, which is the pattern the PAL compares with under the
mask ``0x1c1f2000``. The tag code is held as written and not checked. A store
to a hit line copies the dword in from RAM and regenerates the granule's code.
``fc`` drops the data of every hit way as above, rated the same way, and
``fc.i`` leaves it; MSR reads of the line are unchanged.
MSR 1536 bits 59:48 mark ways the PAL skips; see below for what the model
reports.

Private L3 ways
---------------

The PAL builds its early table at ``0x1000000`` in the L3 itself, before any
DRAM works, with procedure 520 (index in ``r28``, range in ``r29`` and ``r30``;
the PAL's reading of it is in the chips repository's ``software/firmware/snprom/pal-msrs.md``). Each CPU
runs the same table builder, and the builder swaps entries in place without a
lock, so the range must be private to each CPU. The model gives each CPU an
address space of its own: a range tag write (command ``0x94c00000000007ff``
for way 0, a way index in bits 15:11 of MSR 1544, tag in MSR 1545) with state 3
puts 256 KiB of zero-filled RAM at the tag's address, over system memory and
for that CPU only. A write of MSR 1504 that clears every one of bits 16, 24,
32, 33, 40 and 41 after one was set (the PAL's enable bits, ways 24, 32 and 33
on one CPU id path and 16, 40 and 41 on the other) removes every way; a system
reset does too. The PAL's own state 0 range writes, an invalidate sweep, and
its other changes to MSR 1504 (bit 48, say) leave the ways alone. Nothing is
written back to system memory, and other CPUs, DMA and the host see only
system memory. The way count is 24, the largest part the model sizes (6 MiB).

This is an *approximation*. What the PAL's state 3 means to the L3, whether
lines are written back on disable, and what the other bits of MSR 1504 and
1040 do are unknown, and so is whether the real range is private or only
coherent in a way the PAL's single-writer use hides. The entry keys on the tag
install and the exit on the MSR 1504 clear (inferred from the PAL's order of
writes, not from a description), and it accepts any memory attribute. The
page-table walker, ``fc.i`` and the physical-range invalidation, and the
``br.ia`` image check read through the CPU's own view and see the ways, as
the CPU's loads do (*inferred*, and *unknown* for hardware; see
:ref:`ia64-cpu-memory-view`).

The Montecito-class types (family ``0x20``) use the same ways for the same
call, with different registers. The PAL (PAL_B 9.68, ``0xff971670`` to
``0xff9724e0``) sets bit 41 of MSR 616, installs one range tag write (command
``0x8406`` in MSR 522, state 3 and the address shifted right by 20 in MSR 521
bits 53:24, lines 0 to ``0x7ff`` in MSR 520 bits 12:0 and 30:20, the way in
bits 16:13), and the last disable clears bit 41. The model maps the way at the
tag's address, zero-filled and private to the CPU, while bit 41 is set, and
drops it, with no write-back, when the PAL clears it. State 0 sweeps do not map
anything, and a repeated install at the same address keeps what the way holds.
The PAL also sets MSR 480 bits 17, 32 and 33, but a model boot shows it
clearing bits 32 and 17 before the range ends, so only MSR 616 bit 41 marks it. This is an *approximation* of
the cache-as-RAM that PAL 520 sets up: the model does not hold the lines in an
L3 array, ignores the lines' parity bits and the data the PAL writes into
them, and always gives a whole 256 KiB way. That the range is private on a
real part is inferred from what the SAL's table builder needs (chips commit
``53286ffc8a50``, ``devices/shub/shub2-to-shell.md`` section 4d and
``devices/montecito/README.md``, "PAL 520: the private range at 0x1000000").

The PAL's data tests store with ordinary stores and then read the arrays back
(sub-test 3, ``0xfff015b0``). A line the port does not hold therefore reads as
the RAM contents of the latest line stored to its set, for either way, with
the Hsiao check bits of that data in array 9. This is a convenience mapping of
the PAL's own way argument, not a cache model: no allocation, replacement or
eviction rule is known, a read of a set nothing was stored to returns zeros,
and a line written only through the tag array has no data of its own. The port
watches stores only after its first array command (a pointer test per store
otherwise), through the ALAT write-end helper.

A load from a line the port holds recomputes the check bits of the dword and
XORs them with the stored ones. No difference logs nothing. An odd number of
differing bits (a single flip) stores ``0x100001`` in MSR 1505 and an even
number (two adjacent mask bits, also across the halves) ``0x080001``. The PAL
clears the log itself. Eviction and state transitions other than a store are
not modelled. The port warns once, traces
``ia64_msr_estimated_completion``, and is on the revisit list.

MSR 1536 L3 ways
----------------

PAL_CACHE_INFO for the L3 (PAL_B 5.73 at ``0xffea0430``) computes its
associativity as twice the number of *clear* bits of MSR 1536 bits 59:48 and
its size as 256 KiB per way, and PAL group 11 skips ways 2*i* and 2*i*+1 for
each *set* bit *i*. The PAL never writes these bits and no document gives
their value. A read therefore reports the model's L3: the CPU variant's L3
size divided by 512 KiB gives the number of clear bits, and the bits above them
are set, so ``madison-1600-3m`` (3 MiB, 12 ways) reads ``0xfc0``. This is an
*approximation*: which bits a real part sets is unknown, only their count is tested
by the PAL. The model warns once and traces
``ia64_msr_estimated_completion``. The other bits of MSR 1536 stay plain
storage.

MSR 1559 clock ratio
--------------------

The PAL's CPU test (PAL_B 5.73 at ``0xffe8e890``) reads MSR 1559 once and
dispatches on bits 26:22 through a table of bundles. A value below 8 lands
back in the dispatch code, which then loops on itself without reading the MSR
again. The model reports ``itc_frequency_hz / frequency_base_hz`` in those
bits, 16 for the 1.6 GHz Madison, and warns once. Every value from 8 to 23
takes the same path in the table, so the choice does not change what the PAL
does next. What the register holds is *unknown*; reading it as the processor
to base clock ratio is *inferred* from the table, not from a source.

Bits 21:19 of the same register carry the processor's slice, read from bits 8:7
of its ``sapic-id``, with the two slice bits swapped: slices 0, 1, 2 and 3 read
0, 2, 1 and 3. The PAL shifts them left by one into ``r33`` (SHub 2 image:
PAL_B 5.73 at ``0xff848b38``, PAL_B 2.25 at ``0xff8e9108``; *software
expectation* from the shipped image, for family ``0x1f``), and the SHub 2 first
stage reads ``r33`` bits 2:1, swaps them and writes them to ``cr.lid`` bits
24:23 (SAL_A at ``0xff6747e0``, *software expectation*). That path is the one
taken when the processor-type word at ``0x2_2011_0010`` reads 0, as the model
has it; the other path, which reads bits 3:2, is not modelled. The values per
slice are a *software expectation* from those two reads. The encoding in
silicon is *unknown*. SHub 1 only has slices 0 and 2, which read 0 and 1 as
before. The test that pinned the old halving used ids ``0x0200`` and
``0x0380``, slices 4 and 7, which no machine creates (the node builders make
ids up to ``0x0100`` only; with the new mask ``0x0200`` wraps to 0). Family
``0x20`` PALs take part of ``r33`` from MSR 1176 instead; the Montecito-class
types model that (see the approximation table).

Before the change, a run of the stock SHub 2 PROM on the Altix 4700 was
seen to return bits 21:19 = 0 for both processors, and CPU 1's ``cr.lid``
stayed 0 after the SAL_A write at ``0xff674b80`` (evidence directory
``altix-msr1559-2026-11-26``, step0-base). Both processors then wrote 1 to the
election alias at ``0xff674690``.

A second run of the same PROM (the SHub 2 image of snprom 10.54, sha256
``3ea833181fda8968a5297043f2260d2fc255983ecca1d418292ee008b5e2c793``) changed
only this register's model (evidence directory
``altix-4700-election-proof-2026-11-26``). It showed this:

- In the model run, CPU 0 reads MSR 1559 ``0x04000000`` and ``0x0400080f``,
  bits 21:19 = 0, as before.
- In the model run, CPU 1 reads ``0x04100000`` and ``0x0410080f``, bits 21:19
  = 2. Its ``cr.lid``
  is ``0x800000`` before the write at ``0xff674b80`` and stays ``0x800000``
  after it; the unmodified model left it 0.
- CPU 0 stores 1 to the election alias at ``0xff674690``, with the election
  word reading 0 beforehand. CPU 1 stores 2, with the word reading 1 beforehand.
  Before, both stored 1.
- Both processors read 1 at ``0xff6746a0`` and ``0xff674540``, as before, so
  those reads do not tell the slices apart.
- The progress writes split over two ports: 172 on ``0xf0000000`` and 147 on
  ``0xf0010000``, 319 in all, against 172 on ``0xf0000000`` alone before. That
  the second port belongs to CPU 1 is *inferred* from the ``cr.lid`` formula;
  the log lines do not name the processor.
- The PROM stops where it did before: a refused read of ``0x2000_0180`` and a
  bus error at ``0xff4207b0``. The change moves the election but not the next
  blocker.

This supports slice 1 reading 2 on the zero-read branch of SAL_A. The per-slice
values stay a *software expectation*, and the encoding in silicon stays
*unknown*.

Not observed: the PAL's ``r33`` at the SAL_A entry ``0xff674030`` (no guest
breakpoint was set there; the ``r33`` of ``0x60`` seen at ``0xff674690`` is
later code) and which processor takes the final fault. The run's tree was
an Altix 4700 tree plus only the ``system.c`` hunk of this change, not the
tree of the commit that carries it, and the qtests were not run on it.

MSR 1552 completion
-------------------

The PAL writes a command to MSR 1552 and then polls it until bit 2 is set
(PAL_B 5.73 at ``0xffe89ff0``). On Madison types the model reports bit 2 set in every read of
MSR 1552 once the register has been written, as if each command completed at
once. Nothing says what the bit means or how long a command takes, so this
is an *approximation* and the ``ia64_msr_estimated_completion`` trace event
records each read it changes. Without it the poll never ends.

MSR 1730 training nibbles
-------------------------

PAL_A and PAL_B run two loops on MSR 1728 and MSR 1730. Both set a bit of
MSR 1728, write MSR 1730 with bit 48 set (a strobe) and bit 49 set or clear,
and poll bits 3:0 (or 11:8) of MSR 1730: the first loop until they read
``0xf`` after the strobe is gone, the second until they read 0. The model
latches the nibble that MSR 1728 selects (bit 48: bits 3:0, bit 49: bits 11:8)
at the strobe write: ``0xf`` when bit 49 of the write is set, 0 when it is
clear. Everything else is plain storage, so a read-modify-write keeps the
latched value. This is an *approximation* read from the loops' own writes: no
source says what the bits mean. A real part steps one count per strobe
(*inferred* from the servo loops in the PAL's disassembly) and the model jumps to
the loop's end state, so a loop that needs an intermediate target (8, in the
PAL_A 1.27 and PAL_B 2.25 nibble 11:8) is not exercised on this machine's 5.37
and 5.73 path. Each latch is traced as ``ia64_msr_estimated_completion``.

Processor identity
------------------

``cr.lid`` bits 31:16 (id and eid) are assigned by the platform through the
CPU's ``sapic-id`` property, or ``ia64_cpu_set_sapic_id()`` before the first
reset, and survive reset. They read back exactly as written, as the PAL's
self-test needs. On this machine the firmware reads them as the NASID in bits
22:16 and 31:27 and the slice in bits 26:23 (*software expectation* from the SAL's
use and the SDM's id/eid split), and only slices 0 and 2 occur.

On a machine of several nodes the model gives every node's ``cr.lid`` the same
values, since the firmware has not yet numbered the nodes (in the
model's boots). An interrupt addressed by ``cr.lid`` is delivered to the first
CPU with that value, which is on node 0 (``ia64_cpu_by_sapic_id``), whichever
node sent it. Whether any firmware or guest sends one in that window is
*unknown*, and so is what silicon does; this was not traced and is not
modelled.

CPUID register 3 reads family 0x1f, model 1, revision 5 and four further
registers (Itanium 2 reference manual Tables 12-1 and 12-2: 6 MB-class
model). CPUID register 4 reports only the long-branch bit. The manual's
Table 12-3 defines the bits (long branch, spontaneous deferral, 16-byte
atomic operations) but not what a given part sets. That Madison sets only
long branch is *inferred*: a 2006 linux-ia64 thread presents the 16-byte
atomic operations feature as new with Montecito. So ``ld16``, ``st16`` and ``cmp8xchg16`` raise Illegal Operation here.

The Montecito-class types (family ``0x20``), ``montecito-9050`` and
``montvale-9140n``, run the stock SHub 2 PROM on the :ref:`Altix 4700
<altix4700>` machine from reset to ``altix login:`` with the Debian 7 disk, the
PROM counting "2 CPUs on 2 nodes" and the kernel "Brought up 2 CPUs", in 3 of 3
starts of each type on the merged code (optimised build, 115 to 136 s from the
first trace byte, nothing typed at the prompt) and 3 of 3 of each before the
branch was replayed onto trunk. A Madison control booted the same way. The runs
took the types from a hand-edited catalogue that was not committed (evidence
``ia64-montecito-land-2026-12-31``, ``ia64-montecito-r7-2026-12-31``). The
approximation table below lists every behaviour the model supplies for these
types, each rated, with what it rests on and what would settle it. Not checked:
a login typed at the prompt, ``/proc/cpuinfo``, the 450, 350 and 330 guests, a
debug build and real hardware.

Guest time
----------

The ITC is QEMU's virtual clock scaled to the CPU type's ITC frequency plus
a per-CPU offset, and the interval timer is a QEMU timer per CPU on the same
clock that also wakes a halted CPU. With ``-icount`` the whole machine is
deterministic; without it the virtual clock runs at host time, so a guest
that executes far slower than silicon (by a factor no source gives) sees time
pass relative to its own instructions.

The ITC frequency depends on the processor family. On a Madison it is the core
clock, 1.6 GHz for ``madison-1600-3m``, and the model uses that. On family
``0x20`` (the Montecito and Montvale types) it never is the core clock, and the
Madison rule does not carry over. PAL_B forms the ITC ratio as a multiplier
from MSR 1176 bits 31:28 over a divisor D from MSR 1165 bits 4:3 (D is 4, 8, 16
or 32), with a bus ratio of 1/1, and the SHub 2 PROM takes the ITC rate as the
bus clock times that ratio, or twice the bus clock if PAL fails (*established*
as code: chips ``devices/montecito/README.md``, section "Frequency ratios", at
``e3ed10626a57``, for PAL_B 9.68 and 1.14). The bus clock is not a constant
either: SAL_FREQ_BASE type 0 decodes ``SH2_FSB_POWER_ON_CONFIG`` (``0x2001_0008``)
bits 63:60, where 0, 2, 4 and 6 give 200, 266, 333.5 and 400 MHz (*established*
as code). For a 1.6 GHz part with a 400 MHz ITC, D is 4 (*inferred*): cpuinfo
captures of 9140N machines show 1.6 GHz with an ITC of 400 MHz, and the captures
are not known to come from SGI machines. The 9050's D is *inferred* more weakly,
from those captures and the PROM's fallback; no 9050 capture was read.

The model runs the ITC of the Montecito and Montvale types at a quarter of the
core clock (400 MHz for ``montecito-9050`` and ``montvale-9140n``); the Tukwila
types run at 400 MHz whatever their core clock. For the 9050 and the 9140N, and
the types the MSR 1176 row below adds, it also supplies what PAL reads, so that
PAL and the model agree: ``SH2_FSB_POWER_ON_CONFIG`` bits 63:60 are 0 (a 200 MHz
bus, the only bus clock the model offers); MSR 1165 bits 4:3 are 0 (D = 4); MSR
1176 bits 31:28 are 2 on the 9050 (PAL_B 9.68, model 0) and 7 on the 9140N
(1.14, model 1), which the two PALs map to the same multiplier of 8, and bits
26:22 are 0; MSR 1164 bits 11:0 and bit 35 are 0 and MSR 1171 bits 5:4 are 0 at
reset.
By the chips tables PAL then returns a processor ratio of 1600/200, a bus ratio
of 1/1 and an ITC ratio of 8/4. That is an *approximation* of the register
contents (the hardware source of these bits, the reset straps or fuses, is
*unknown*). Two runs read the processor and ITC ratios back through Linux
3.14 on the :ref:`Altix 4700 <altix4700>`, which printed ``base freq=200.000MHz,
ITC ratio=8/4`` and ``cpu MHz : 1600.000`` on ``montecito-9050`` and
``montvale-9140n`` (evidence ``ia64-freq-ratios-2027-01-01``). No run read the
bus ratio back: the kernel does not print it. The types that row leaves out read
0 in MSR 1176 bits 31:28: they need another bus or no source gives their code.
MSR 1171 is plain storage that the PAL writes itself soon after reset, and PROM
runs show it holding the PAL's own values (with bits 5:4 at 2) when read later;
only its reset value is the model's.

Some runs of the RHEL 5.11 kernel
print ``Oops: timer tick before it's due`` and the kernel goes on; two
independent boots (a 350 and a 330, in model runs) logged none. A trace of ``ia64_itm`` and
``ia64_sapic_vector`` over a two-processor boot (4.2 million timer interrupts)
printed 1212 such lines. 627 of them show a ``cr.itm`` value the trace has
armed, and each is a tick pending behind the one in service, by the mechanism
below. The other 585 print a value the trace does not show written to
``cr.itm``; their cause is *unknown*. The mechanism: the handler writes ``cr.itm`` ahead
and the ITC passes the old match before its end of interrupt, so one more tick
is pending behind the one in service and is taken at once, with ``cr.itm``
still ahead of the ITC. The SDM says nothing that withdraws a pending tick when
``cr.itm`` is rewritten, so the model keeps it. The ITC runs on host time: the
median gap from a tick to the handler's ``cr.itm`` write is 55 microseconds of
ITC, 0.33% of the gaps outlast a tick and the longest is one second, which the host
holding the thread would explain (*inferred*). This is seen in a model run; the model cannot hide it
short of counting instructions with ``-icount``, which the launcher takes for
these machines only as a pass-through argument. With ``-icount
shift=0,sleep=off`` the same boot printed none up to the service start-up
(``Starting autofs``), where the run above had printed 67; it did not reach the
login prompt in the hour allowed, so the rest is untested. The SHub real-time
clock runs from the same clock.

The limit, as measured in model runs. A trace of a two-module boot shows the
steady state (interrupt fires, is raised, accepted, ``cr.itm`` armed, end of
interrupt) about 1.45 million ITC ticks apart, one kernel tick. The ``Oops`` chain
starts when the handler's work after it arms ``cr.itm`` outlasts one tick,
which a host stall of a millisecond or more does: the next match fires while
the handler is in service, the interrupt latches, and it is taken right after
the end of interrupt with the ITC still below the new ``cr.itm``. The kernel
then prints the ``Oops`` line, which takes one to three milliseconds on the
serial console and so recreates the same state, and the chain continues. The
interval timer's fire lateness over that trace had a median of 24 microseconds
and 4% of the fires were more than one millisecond late. A one-module boot
printed 78 ``Oops`` lines and a 16-module boot, 32 vCPUs on 16 host CPUs at a
host load average of 165 to 290, printed 78652. The arm and fire arithmetic
matched the written ``cr.itm`` exactly in every event checked; 33 of the 78
lines of that one-module boot did not match an arm event, which may be a
``cr.itm`` written with the ITC already past it (that traces no arm event); the
cause is *unknown*. The model does not hide this, and the ``sn_console.c:975``
``WARNING`` the 2.6.18-398.el5 kernel prints is called from ``timer_interrupt``
through ``printk`` inside that ``Oops`` print; which test in that kernel raises it
was not read (its source was not available, and the mainline 2.6.18 file has no
``WARN_ON``).

The PROM's PAL_B self-test needs an *approximation*. It reads the ITC, writes
the ITC and ``cr.itm`` 100 ticks ahead, rewinds the ITC, spins on it and
requires exactly one delivery of the interrupt (PAL_B 5.73 at ``0xffeebde0``,
read in the stock image). Silicon covers the first writes in a few cycles;
the model, on a wall-clock-driven clock, can take thousands of ticks between
those instructions (in a model run under host load). So a write of the ITC arms the
match from the value written, not from the clock after the write; a write of
``cr.itm`` that the ITC has already passed arms nothing, except one
the ITC passed by 100 ms or less, which raises the interrupt once, as does a
``cr.itv`` write that unmasks the timer for a match not yet raised (see the
``cr.itm`` and ``cr.itv`` rows of the :ref:`Altix 3000 page <altix3000>`); and a
read of ``ar.itc`` that returns a value at or past an armed match raises the
interrupt before it returns, ends its translation block so the interrupt is
taken before the next bundle, and disarms the match until the next write of
``cr.itm`` or the ITC, which the ``cr.itv`` repair honours too. The QEMU timer
is the backstop. The hardware rule for a
match the ITC has passed is *unknown*. Under ``-icount shift=0,sleep=off`` at
``-smp 1`` the stock PROM reached the EFI boot selection countdown (3 seconds
of 10 left) when a 580 second wall limit ended the run; it did not reach the
shell in that time. The reset write of the ITC does not arm the timer.

The Montecito-class types read MSR 1163 as the virtual clock. Under ``-icount``
that read starts I/O accounting and ends its translation block, as an
``ar.itc`` read does, and so does every other MSR read. On the :ref:`Altix 4700
<altix4700>`, ``montecito-9050`` and ``montvale-9140n`` with ``-icount
shift=0,sleep=off`` ran the stock PROM to ``Found 6 objects (1 chipsets, 4
routers, 1 iochipsets)`` and the start of the I/O module's ``xtalk``
initialisation, and QEMU was still running at the 180 s limit (in model runs,
one of each; evidence ``ia64-icount-fix-2026-12-31``). How far past that they
get under ``-icount`` is unmeasured, and neither reached the shell. The case
``ia64/msr1163-counts-under-icount-on-montecito`` of ``ia64-cpu-test`` reads
MSR 1163 on both types under ``-icount shift=0``.

A ``madison-1600-3m`` Altix 4700 with ``-smp 2`` under ``-icount
shift=0,sleep=off`` reached ``Shell>`` after 34 min 55 s of wall time, about 263
s of guest time by CPU 1's ``ar.itc``. Without ``-icount`` the same start took
64 s wall and about 72 s of guest time (one run with ``-icount``, two without,
in model runs under heavy host load; evidence
``ia64-icount-erases-2027-01-01``). In both modes the stock PROM erases six
128 KiB sectors of the flash variable store: CPU 0 enters the erase routine at
``0xff4dea10`` six times, with sectors ``0xa`` to ``0xf``, and each erase is a
loop of 65,536 stores (*established* from the trace). ``-icount`` adds no
erases. Two polls of the running ``-icount`` trace put a store at about 3.6 ms,
which is about 24 of the 35 minutes in those loops. About 10 minutes are
unexplained. Whether the rate holds between the polls, and why a store costs
that much under ``-icount``, are unmeasured.

Floating-point Software Assist
------------------------------

The PAL's floating-point self-test runs famax, famin, fcmp, fcvt.fx, fma,
fmax, fmin and frsqrta on unnormal operands with the D trap enabled and expects
the Software Assist fault (ISR.code 0x08, vector 0x5c00), not the
Denormal/Unnormal fault. The SDM lets a processor signal SWA at any time for
operations that consume denormals (Vol. 1 5.4.1.2), and no public Itanium 2
document says which operations Madison sends to SWA. The model raises SWA, with
the FPSR flags untouched, when exactly those instructions consume an unnormal
operand, whatever the D trap mask. fnorm, the add and multiply family, and
frcpa keep their SDM D response: SAL_B runs ``setf.sig`` then ``fnorm`` on
integers before anything can print, so SWA there would be wrong. Normal
operands never take SWA. This is an *approximation*: the PAL's own test expects SWA from these
instructions and nothing says which others Madison sends there. It is
traced as ``ia64_fp_swa_estimated``.

Reset
-----

A machine reset enters every L1 first, then the devices on the system bus with
the SHubs among them, and holds each processor once (in a model run:
``tests/qtest/sgi-altix350-test.c`` reads the order of one module from the
``resettable_phase_enter_exec`` and ``resettable_phase_hold_exec`` trace
events, and a hand run of the 16-module single-plane layout entered its 17 L1s,
the routers' included, before anything else). An L1 is on no bus, so the board
registers it for reset itself, ahead of the system bus. A processor is on no
bus either, so the node registers each one the same way after realizing it; it
is also reset once at realize (in a model run: one ``cpu_reset`` event for each,
before the first machine reset). An L1 has only an enter method and a SHub only
a hold method, so the L1's reset action runs before the SHub's whichever order
the two are registered in (*inferred*, from the order the three reset phases
run in). The order on a real module is *unknown*.

A reset clears a processor's state whole, a checkstop and any pending interrupt
included, and puts ip at ``0xffffffb0``, Madison's reset entry (*inferred*; the
vector was already the model's choice). The qtest checks the clearing on
cr.iva, which a program in the flash sets on each processor and a machine reset
zeroes (in a model run; ip cannot show it, because the program starts at the reset
vector). Before this change a machine reset left every processor running
(in a model run): a running PROM stayed unresponsive on the 350, and on the 3300 it
died on a read of a memory claim the SHubs' reset had withdrawn (that cause is
*inferred*). With it, a processor at the EFI shell is back in the PAL a few
seconds after ``system_reset`` and reaches the shell again (in a model run: one run
each on a 350 with two processors, which printed two banners, and a 3300, in a
build that held only the registration). That a Linux guest on a 350 then
reaches a login is *unknown*: none has been rebooted (below). A machine reset
does not clear the flash and clears each node's RAM
(:ref:`SN2 node <altix350-sn2-node>`); whether a real machine's memory
survives a warm reset is *unknown*. Every virtual CPU is paused for the whole
reset, so the order of the processors against the L1 and the SHubs cannot be
seen by a guest (*inferred*, from the main loop's ``pause_all_vcpus``; not
tested).

No 350 guest has been rebooted since the SHub started delivering INIT, so what
a ``reboot`` does here is read from the shared SHub code and is *inferred*. The
PROM's reset path stores ``0x8000000000000005`` (``0x...1005`` with ProPack) to
``SH_IPI_INT`` (``0x110000380``), delivery type 5, taken to be INIT, just
before it asks the system controller for a reset. The SHub parks the processor
the store names (*software expectation*, with the park an *approximation*: see
the :ref:`SHub page <sgi-shub>`), and the :ref:`Altix 3000 page <altix3000>`
records a 3300 guest rebooting to its login on the same code. Before that delivery the SHub refused the store,
the processor checkstopped and QEMU quit: the kernel printed "Restarting
system." and QEMU exited within seconds, with no PROM banner and no machine
reset (in a model run: Red Hat Enterprise Linux 5.11 in three runs and SUSE
Linux Enterprise Server 9 with the ProPack 4 SP3 kernel in one).

Unsupported accesses
--------------------

An access the SHub or another device does not implement is logged with its
address, direction, width and write value (``-d unimp``) and fails with
``MEMTX_DECODE_ERROR`` where nothing is modelled or ``MEMTX_ERROR`` where the
register is but the effect is not. A qtest access sees only the log and the
error; a processor access that fails is a checkstop (below), and ``-action
panic`` decides what the VM does. An address no region covers is
unassigned memory and fails the same way, unlogged. This is model
instrumentation, not a claim about the hardware's error response. Unknown
registers never return successful zero reads or acknowledge writes as if they
had implemented hardware effects.

A failed processor access is a checkstop, not a machine check; see
:ref:`ia64-refused-access` and the estimates table.

What the stock PROM does with a machine check is read from its code in the
chips notes (``software/firmware/snprom/pal-b-halts.md`` and
``software/firmware/snprom/smp-and-timers.md`` in the chips repository, at
``efef3fe93b11``); these are *software expectation* from the shipped image and
the addresses are PROM image addresses. The PALE_CHECK vector (*inferred* to be
``0xffffff90``) branches through ``0xffff8a80`` to a PAL_B stub at
``0xffe88080``, which requires bit 56 of MSR 1640 and otherwise takes the error
exit at ``0xffff8120`` with ``r30`` set to 2. The handler at ``0xffeca570``
takes the pointer to the processor's minimum state from MSR 1640 bits 49:9; the
chips notes match the layout it writes to SDM figure 11-2 (p. 2:304); that is
the notes' reading, not checked against the SDM here. Stage 2 (``0xffe99bc0`` to ``0xffe9b6c0``)
decodes the error from about ten MSRs: it reads MSR 1558 (bit 13 valid, bits
20:16 a cause code, bits 25:21 a structure code) and MSR 1417, 1087, 1039, 1537,
1282, 1279, 1779, 1168 and 1572. The path then calls SAL with function 1
through the pointer at ``0xffffffe8`` (SAL_A at ``0xffc4e000``). SAL returns to
the interrupted code through ``PAL_MC_RESUME`` (PAL_B index 26 at
``0xffe9e3e0``) when its classification returns 4, which needs the processor
state parameter's uncontained and corrected-error bits clear and the saved
instruction pointer inside a registered no-fault range; a classification of 2
reaches the same routine with a different argument (``new_context`` 1 where 4
uses 0), and the notes do not say what it means.
The model delivers none of this, because the values a bus error latches are
*unknown*: the notes list the meaning of MSR 1640 bits 4, 7, 53, 56 and 57, of
MSR 1558 and of MSR 1417 as not settled, and which combination an empty-slot
read produces as unknown. A guest that expects to recover from a bus error sees
a panic instead.

The chips repository's PROM reset-path register list
(``devices/shub/prom-reset.md``) records the SHub accesses found by reading the calls from reset to the
console start. Method tables it did not trace may touch more. The :ref:`SHub model <sgi-shub>` answers those accesses with what
the list says the code needs. Each answer is *software expectation* for
what the PROM requires, not a hardware reset value, and the model page
rates the approximations. Registers outside that list, such as the
directory contents and the network interface, are refused at the
first access.

The node UART's interrupt path, the DIMM contents, the memory controller and
the PCI discovery results are approximations, each rated in the table below.
They are enough for the PROM to print its console, test memory and the
processor, and reach its EFI shell (the functional test below runs exactly
that), but no hardware measurement backs them.

Commit ids quoted on the IA-64 pages before 2027-01-01 name commits of the
trunk as it was before it was rebased onto upstream QEMU v11.2.0. The changes
are the same but the hashes differ on today's trunk. The last pre-rebase tip,
``df9154be56da``, is still on the forge as the head of pull request 3324.

Behaviour to revisit
--------------------

Every behaviour the model supplies without a source is listed here with its
rating, the evidence for and against and what would settle it.

.. list-table::
   :header-rows: 1
   :widths: 30 14 32 24

   * - Behaviour
     - Where
     - Evidence
     - How to settle
   * - Reset vector ``0xffffffb0``
     - ``cpu.c`` reset, ``altix350.c``
     - Inferred. For: patent US7305544B2, a Merced trace, the PAL_A layout, and the processor state PAL_A expects at reset entry. Against: no Madison manual states it. The Montecito-class types (family ``0x20``) use the same vector, inferred from the SHub 2 PROM's single reset stub and Linux's KVM start address; no 9000-series document numbers it (chips ``software/firmware/snprom/itanium-family-0x20.md``).
     - A Madison or 9000-series reset trace or manual text.
   * - Unknown MSRs: indices 0 to 2047 are write-through storage, reads return the last write or 0; an index of 2048 or more reads 0 and drops the write
     - ``arch/system.c``
     - Approximation for the storage, inferred from the PROM for the range. For: nothing needs more so far; the PAL executes a ``mov`` with index ``0xf80001`` and goes on, and a Reserved Register/Field fault there stalls the stock PROM. Against: which indices a Madison implements is unknown, and MSR 1536 and 1715 reset values are unknown and steer PAL branches. MSR 1715 bits 15:8 are compared with the PAL_B header revision byte by a signed less-than: 0 accepts every entry, as does any value up to 5, and a value above 5 skips the PAL_B 5.73 entry (inferred).
     - A rated description per register; replace each one that gets one.
   * - ``br.ia`` with ``r5`` 0 and a table in ``r2`` reports the load done (``r1`` 0)
     - ``arch/rse.c``
     - Inferred. For: the first 256 qwords of the table match what the PAL's MSR 1224 loader writes, so the use reads as a table load. A nonzero ``r1`` on return sets MSR 1640 bit 59. Against: what the callee does with the table is unknown.
     - Hardware behaviour or a source for the PAL table format.
   * - ``ar.rnat`` keeps its value across a ``mov ar.bspstore``
     - ``arch/system.c``
     - Software expectation. For: Linux's syscall entry from kernel mode (``.break_fixup`` in ``arch/ia64/kernel/ivt.S`` in Linux, used by ``kernel_execve``) writes ``ar.rnat`` and then ``ar.bspstore``, and needs the NaT bits it wrote. Against: the SDM (Vol. 2 6.5.3) leaves RNAT undefined after the write.
     - A test on a part.
   * - Reserved M word ``0x108000000`` halts until an interrupt is pending (whatever psr.i says) when MSR 1553 bits 43:42 are set, else runs the cache-array command armed in MSR 1546 bit 63, else does nothing. The model never clears the arm bit, so the halt check comes first. The B word ``0x48000000`` returns from interruption (IP from ``cr.iip``, PSR from ``cr.ipsr``, ``cr.ifs`` ignored). Both run on a family 0x1f CPU at privilege level 0 with qp 0 wherever they are fetched, and fault otherwise
     - ``translate.c``, ``exception.c``
     - Inferred for the M word. For: all five PAL sites that run the word with no command armed (PAL_HALT_LIGHT, PAL_HALT and three others) set MSR 1553 bits 43:42 just before it, and the PAL's wake logic reads no wake register. Against: nothing documents the word, the bits' meaning as halt depth is a reading, and whether hardware needs a mode the PAL sets is unknown. No fetch address can gate it: the PROM runs the same words from its RAM copy of the PAL at an address the SAL picks. The B word is inferred rfi-like (12 sites in PAL_B 5.73, each ends a block, three after writes of ``cr.iip`` and ``cr.ipsr``). The stock PROM boot to the EFI shell reaches none of them.
     - What the words do on hardware (PAL source or a test on a part); a guest path that reaches the B word.
   * - An idle guest processor of a Madison type or the Montvale never reaches the halt word: the kernel's idle pass calls PAL_HALT_LIGHT and gets a success return with nothing halted, so each vCPU's host thread stays at about one full host core at the login prompt. On the Montecito the call enters the PAL and the halt word runs
     - none for the Madison and the Montvale (the stock PROM's PAL entry stub, run as it is); for the Montecito, the halt-word row below (``arch/exception.c``)
     - *established* for the stub, *inferred* for a real node. The PROM puts a 7-bundle PAL entry stub in RAM at physical ``0x1fff800`` and the kernels call it instead of the PAL. For PAL indices 28, 29 and 522 it reads ``cpuid[3]``, and unless bits 39:16 are ``0x2000`` (Itanium family 0x20, model 0, the Montecito) it zeroes ``r8`` to ``r11`` and returns without entering the PAL. The Madison (bits 39:16 ``0x1f01``) and the Montvale (model 1; the model's ``montvale-9140n`` reads ``0x2001``, ``target/ia64/cpu.c``) take that return, so the halt word above never runs after boot on them. The Montvale's path is *established* as code and its busy loop in idle is *inferred*. On the Montecito, SAL sends PAL_HALT and PAL_HALT_LIGHT into the PAL_B halt body: the halt word ``0x108000000`` is at ``0xff982166`` in PAL_B 9.68 and the PAL_HALT_LIGHT entry is at ``0xff964740`` (*established* as code; chips ``devices/montecito/README.md``, "The halt path", and ``software/firmware/snprom/itanium-family-0x20.md``). The guest reaches the halt word as the only non-architected instruction on that path. What wakes it on hardware is *unknown*. In the model a Montecito type halts there when MSR 522 bit 62 and MSR 690 bit 45 are set, and wakes for any interrupt that TPR and the vectors in service leave unmasked, whatever psr.i says (``target/ia64/arch/exception.c`` and ``interrupt.c``). Not checked: a Montecito type idling at a login prompt, so the host CPU of its vCPU threads is not measured. Seen on a 3300, a Bx2, a 4700 and a 350: all 24 sampled instruction pointers on a 3300 were in the kernel's ``snidle``, called from ``arch_cpu_idle`` around its PAL_HALT_LIGHT call; 36,396 PAL_HALT_LIGHT calls in one trace window raised no halt event; RHEL 5.11 made 3274 calls in 20 s. Host CPU per vCPU thread was 96.8 to 99.6% in one run per configuration (a 3300, a Bx2, a 4700 and a 350, all Madison). The same stub is in ``shub1snprom.bin`` and ``shub2snprom.bin``. A real Madison node running this PROM would spin the same way (*inferred*). The model does not change it: sleeping the thread would mean matching the stub's bytes in guest RAM, or guessing from a loop's shape, and a guess can lose a wakeup when another processor wakes a polling idle task without an interrupt.
     - A Madison part with this PROM, or the PAL's own answer for PAL_HALT_LIGHT; for the Montecito, what wakes the halt word on a part.
   * - Reserved word ``0x21b0000000`` (opcode 1, ``x6`` 0x36, ``r3`` set) runs as a no-op
     - same
     - Approximation. For: sits in a 128-byte-stride loop next to ``fc``. Against: reserved in SDM vol 3 Table 4-45 (Illegal Operation architecturally); the firmware executes it; run as a no-op because the model has no cache state to write back; effect unknown.
     - As above.
   * - MSR 1212 bit 14 after a ``0x9021`` command; bits 13:0 ``0x317c`` and MSR 1226 constant (cpuid revision 4 to 8)
     - ``arch/system.c``
     - Approximation. For: the PAL's own compare constants. Against: makes the known-answer test pass by construction, and no source describes the bit or the command.
     - The real register contents.
   * - On a Madison CPU type MSR 1552 bit 2 reads set once written
     - ``arch/system.c``
     - Approximation. For: the PAL polls it after each command. Against: no source on the bit or a command's duration. Groups 4, 10, 11 also poll bit 4. The scan of PAL_B 9.68 and 1.14 finds no constant-index access to MSR 1552 and finds it in the Madison PAL_B 5.73 and 2.25 (*established* as the scan's result; computed-index accesses stay unresolved, so that the family 0x20 PAL never uses it is *inferred*), so the Montecito-class types keep plain storage and the write of bit 4 does not restart the cache-array replacement masks.
     - A description of the register.
   * - MSR 1559 bits 26:22 report ``itc_frequency_hz / frequency_base_hz`` (16)
     - ``arch/system.c``
     - Approximation for the register. A *software expectation* from the PAL code (chips ``software/firmware/snprom/smp-and-timers.md``, ``7e7f3d68caf9``; what the model-specific register holds is unknown): PAL_FREQ_RATIOS returns M/2 for M in bits 26:22, SAL_FREQ_BASE is the constant 200 MHz (on the SHub 2 PROM it is decoded from ``SH2_FSB_POWER_ON_CONFIG``, which the model reads as 0: 200 MHz), so M 16 gives the 1.6 GHz ITC a RHEL 5.11 boot prints (base 200 MHz, ratio 16/2, ITC 1600 MHz). The CPU class's own base (100 MHz) and ratio (16/1) are the model's factorisation of the same product. Against: the register's definition is unknown.
     - The register's definition.
   * - MSR 1559 bits 21:19 are the slice from ``sapic-id`` bits 8:7, its two bits swapped
     - ``arch/system.c``
     - Approximation. For: the PAL builds ``r33`` from these bits and the SHub 2 SAL swaps two of them into ``cr.lid``, so slices 0 to 3 need 0, 2, 1, 3 when the processor-type word reads 0; on the Altix 4700 PROM the second processor read 2 and stored 2 to the election alias (in a model run). Against: the bits' meaning in silicon is unknown, the word's non-zero path is not modelled, family ``0x20`` is not modelled.
     - The register's definition.
   * - MSR 1730 training nibbles jump to the loop's end state
     - ``arch/system.c``
     - Approximation. For: read from the loops' writes; thirteen copies of the loop reach target 8, so the end states are exercised. Against: a real part steps one count per strobe (inferred from the servo loops) and the model jumps to the end state; the step size and the reset value are unknown.
     - Servo loop description; test on a part.
   * - MSR 1536 bits 59:48 report the L3 ways of the modelled part
     - ``arch/system.c``
     - Approximation. For: the PAL derives both PAL_CACHE_INFO and its group 11 way scans from the count of clear bits, so only the way count matters. Against: which bits a real part sets is unknown.
     - The register's description, or a hardware read on a 3 MiB part.
   * - Cache-array port: array commands run by the reserved M word, check codes, tags, state, replacement and the logs in MSR 1505, 1509 and 1558 (Madison)
     - ``arch/cache-array.c``
     - Approximation. For: the reading of the PAL and the compares in PAL groups 10 and 11. A physical-mode load sees a modelled line from the first array command until reset, wherever it is fetched from (a throwaway build saw no such load outside firmware code, on the PROM and a SLES 9 kernel boot). Against: one firmware image, and only ``fc`` and the PAL's own invalidation retire a line's data, so a stale line could reach a later load (see the ``fc`` row; a Debian 7 kernel and a compiler run were not covered). The bit meanings of MSR 1505 to 1512 and MSR 1558 are unknown, and so are tag fields the PAL does not compare, the way index, which of MSR 1509 to 1512 logs and the dword-to-injection mapping.
     - Read of the helper against hardware behaviour or a part.
   * - ``fc`` drops the data of every hit cache-array line (first or second level) on the executing CPU and keeps its tag and state; ``fc.i`` leaves the line
     - ``arch/cache-array.c``, ``arch/mmu.c``
     - Approximation. For: the SDM (Rev. 2.3, Vol. 3, page 3:61) has ``fc`` invalidate the line from all levels of the processor cache hierarchy (*established*), and a SLES 9 installer kernel livelocked on a leftover line until ``fc`` dropped it. The SDM leaves ``fc.i`` free either way (not required to invalidate or write back the line, but may); the model's choice, that ``fc.i`` does not drop the line, is an *approximation*. That the modelled lines are a level ``fc`` reaches is *inferred*: the PAL's self-test arrays are test structures, not a documented cache level. Against: the manual invalidates the line, tag included, in every processor's caches; the model drops one CPU's data and keeps the tag, which the PAL reads back. A leftover line on another CPU at the same address survives; whether the PAL leaves lines on every CPU is unknown, and no test runs two CPUs. A leftover line whose memory is written without an ``fc`` (DMA, or a CPU store with PSR.dt set, since only physical-mode stores reach the lines) still answers physical-mode doubleword loads with test data. How the SLES 9 kernel's bytes reached its leftover line, by DMA or by a virtual-mode CPU store, is *inferred*: no physical-mode CPU store hit that page.
     - A PAL data-array read of a line after an ``fc`` on a real board.
   * - Floating-point Software Assist for unnormal operands in the listed instructions
     - ``arch/fp.c``
     - Approximation. For: the PAL's self-test expects it. Against: no public document says which operations Madison sends to SWA.
     - Intel Itanium 2 documentation or a test on a part.
   * - PMU register bits and widths where they differ from 251110-003 (PMD4 to PMD7 bit 47, PMC8/9 bit 32, PMC11 25:0, PMC13 to PMC15, PMD1/3/16 widths); counter width 47
     - ``arch/system.c``
     - Software expectation. For: the model's values equal the masks the PAL itself expects, and the PAL shipped and ran on real Madison parts. Against: the manual says otherwise; the manual may describe an earlier revision.
     - The Madison revision's manual or a register dump.
   * - A full ALAT replaces a valid entry round robin, one pointer for both memory ports
     - ``arch/alat.c``
     - Approximation. For: the manual gives the priority (same register, first invalid, then an approximately FIFO pointer) and the PAL's tests never need the third step. Against: the manual names two advancing pointers, one for each of ports M0 and M1; the model has one because it has no ports; the advance rule is unknown.
     - The pointer rule from a test on a part.
   * - The ITC is the virtual clock at the CPU type's ITC frequency (1.6 GHz for the Madison, a quarter of the core clock for the Montecito and Montvale types; see Guest time); a write of the ITC arms the interval timer from the value written, a read at or past an armed match raises the interrupt before it returns, and a ``cr.itm`` write, or a ``cr.itv`` write that unmasks the timer, with the ITC past the match by more than 100 ms arms nothing, while one past it by 100 ms or less raises the interrupt once unless that match was already raised (Altix 3000 page, ``cr.itm`` and ``cr.itv`` rows)
     - ``arch/interrupt.c``, ``translate/gen-system.c``
     - Approximation. For: the PAL programs the ITC and ``cr.itm`` 100 ticks ahead, rewinds the ITC and requires exactly one delivery (PAL_B 5.73 at ``0xffeebde0``), which silicon covers in a few cycles and a wall-clock-driven clock does not; measured from the clock after the write, the rewind armed nothing under host load and the PAL stalled in its halt at ``0xffe7f100``. A guest that delivers the interrupt on a read is indistinguishable from one that takes it a few instructions later. Against: the hardware rule for a match the ITC has passed is unknown, so an OS that deliberately writes a value less than 100 ms behind, or unmasks ``cr.itv`` that soon after the ITC passed an unraised match, may get an interrupt silicon would not give; without ``-icount`` the guest executes far slower than the clock, so a 2.6.5 kernel logs ``Oops: timer tick before it's due``.
     - A measured gap between the ITC read and the ``cr.itm`` write on a part, or a description of the PAL test; for the ``cr.itv`` repair, what a part raises when ``cr.itv`` is unmasked after the ITC passed ``cr.itm``.
   * - A range tag write with state 3 puts 256 KiB of zero-filled RAM at the tag's address for one CPU, and clearing the MSR 1504 enable bits drops it with no write-back
     - ``arch/cache-array.c``
     - Approximation. For: the PROM's table builder races on shared RAM and faults with two CPUs, and with private ways both reach the shell. Against: the meaning of state 3, write-back at disable and coherence with other CPUs are unknown, and the 24 ways, created when the CPU realizes (6 MiB of lazily committed host memory per CPU), assume a 6 MiB part.
     - A description of PAL procedure 520, or an L3 way test on a part.
   * - Ordinary RAM answers from reset, so the SAL's table at ``0x1000000`` works before memory initialization
     - ``altix350.c``
     - Approximation. For: the PROM stores and reads that table before it trains memory. Against: DRAM training and cache-only execution are not modelled.
     - A description of the memory controller's reset state.
   * - ``br.ia`` with ``r5`` 1 and an image in ``r2`` checks a DSA signature and returns ``r1`` 1 on a bad image, ``r1`` 0 and resume at ``b0`` on a good one; with ``r2`` 0 it resumes after the branch
     - ``arch/rse.c``
     - Inferred. For: the PAL_A image check asks for exactly this verdict, and the algorithm and key are the PAL's own, read from the block at the CPU property ``pal-auth-key-addr`` (``0xffffa1d0``, set by the machine; with the default 0 every check fails). Against: the real service also does work the verdict hides.
     - The service's description.
   * - On a Montecito-class CPU type, ``br.ia`` with ``r5`` 1 returns ``r1`` 0 for an image whose header family byte is ``0x20``, with no signature check
     - ``arch/rse.c``
     - Approximation. For: the two family ``0x20`` PAL_A images carry a signature no known rule verifies, and the PROM stops before any output without an accept. Against: a corrupted family ``0x20`` image is accepted, and the real check and key are unknown.
     - Intel's description of PAL authentication, or the result of the call on a 9000-series part with an altered image.
   * - On a Montecito-class CPU type, MSR 1166 bit 0 always reads 1 and a write of MSR 1166 stores 0; MSR 690 and MSR 1167 are plain storage
     - ``arch/system.c``
     - Approximation. For: every constant-index read of MSR 1166 in PAL_A 7.46 and 1.08 and PAL_B 9.68 and 1.14 spins until bit 0 is 1 and every write stores ``r0`` (established as code); chips ``software/firmware/snprom/itanium-family-0x20.md`` and ``devices/montecito/README.md`` read it as the thread semaphore of Intel erratum 192 (inferred). MSR 690 bit 48 is a retry flag the software sets and clears itself, which plain storage satisfies (inferred). Against: the semaphore is shared by the two threads of a core and the model has no sibling threads, so no other holder ever exists; whether the read takes the semaphore, its reset value and its scope are unknown. MSR 1167 is inferred not to be plain storage, since the PAL reads it back through itself and tests bit 15, and the model keeps plain storage for it. Madison types keep plain storage for all three.
     - Reads of MSR 1166 from both threads of a 9000-series part, or Intel's PAL description; a trace of MSR 1167 read through itself.
   * - On a Montecito-class CPU type at privilege level 0 the reserved M word ``0x108000000`` does not raise Illegal Operation: it completes the array command armed in MSR 522 (bit 63) at once, a ``0x82`` command leaving 0 in MSR 521, and with MSR 522 bit 62 and MSR 690 bit 45 set it halts until an interrupt
     - ``arch/exception.c``, ``translate/translate.c``, ``arch/system.c``
     - Approximation. For: PAL_A 7.46 and 1.08 write an operand to MSR 520, data to MSR 521 and a command with bit 63 set to MSR 522, then run the word (established as code), and PAL_B's halt arms MSR 522 bit 62 and sets MSR 690 bit 45 around it (established as code); that the word does not fault on family ``0x20`` and that ``0x82``, ``0x83`` and ``0x84`` are an array read, write and clear-all are inferred (chips ``devices/montecito/README.md``, ``software/firmware/snprom/itanium-family-0x20.md``). Against: no array is modelled, so a read returns 0 from MSR 521 whatever the array holds and a clear changes nothing, and a write changes only what the next row says (the data registers from MSR 576 are not touched by a read), the command is not cleared in MSR 522, and the halt is the model-specific halt of erratum 192 (inferred). Which array a command addresses, where the disable bit for the instruction is and what real hardware returns are unknown. The other reserved words stay Illegal Operation on these types, and Madison types do not read MSR 522.
     - A trace of the array commands on a 9000-series part, or Intel's PAL description.
   * - On a Montecito-class CPU type at privilege level 0 the reserved B word ``0x48000000``, run with ``cr.iip`` ``0xff000000``, sets ``r8`` 0 and continues at ``b0`` without loading PSR, whatever ``r5`` holds (a value other than 2, 4 or 6 is logged), which accepts any PAL_B image and any per-stepping patch; any other ``cr.iip`` is the next row
     - ``arch/exception.c``, ``translate/translate.c``
     - Approximation. For: PAL_A 7.46 at ``0xffad96bc`` and 1.08 at ``0xffae4acc`` set ``cr.ipsr``, ``cr.iip`` ``0xff000000`` and ``r5`` 2, ``r2`` to the PAL_B address and ``b0`` to the bundle after the word, run the word, then take ``r8`` as the verdict (established as code); the word returns from interruption like ``rfi`` (inferred), ``0xff000000`` is the start of the SHub 2 flash window and holds no code, so an internal service there returns through ``b0`` with ``r8`` 0 to accept (inferred) (chips ``software/firmware/snprom/itanium-family-0x20.md``). Against: the real service checks something and rejects some images, which the model never does, and what supplies the code at ``0xff000000``, what ``msr[759]`` bit 1 and ``msr[640]`` bit 0 do and how the word differs from ``rfi`` are unknown. PAL_B makes the same call with ``r5`` 6 (1.14 bundle ``0xffa86f20``, 9.68 bundle ``0xff9bd700``) and 9.68 with ``r5`` 4 (bundle ``0xff9b7150``), after writing ``cr.iip`` ``0xff000000`` and ``cr.ifs`` 0 itself and presetting ``r8`` to 1; the image is read as a signed per-stepping patch the processor checks and loads (inferred), what it patches is unknown, and the model loads nothing and accepts any image. ``cr.iip`` alone tells this call from the other uses, and ``r5`` is an argument to the code at ``0xff000000`` and scratch elsewhere (inferred, chips ``software/firmware/snprom/itanium-family-0x20.md``, section "Every other use of the word", at ``f40b3ebd``), so the model no longer gates on ``r5``. The other uses are the next row. Madison types still return from interruption to ``cr.iip``.
     - A trace of the first fetch after the word on a 9000-series part, or Intel's PAL description.
   * - On a Montecito-class CPU type at privilege level 0 the reserved B word ``0x48000000``, run with any ``cr.iip`` other than ``0xff000000``, does what ``rfi`` does: PSR from ``cr.ipsr``, IP and slot from ``cr.iip`` and ``ipsr.ri``, and the register frame from ``cr.ifs`` only if ``cr.ifs.v`` is set; no other register or MSR changes, no Illegal Operation, and it never waits for an interrupt
     - ``arch/exception.c``, ``arch/rse.c``
     - Inferred, an approximation. For: PAL runs the word 33 times per PAL_B image with ``cr.iip`` set to the next bundle to change PSR in place, twice with ``cr.iip`` at the caller's ``b0``, and 11 times at the exit of a register-restore routine that returns to the state already in ``cr.iip`` and ``cr.ipsr`` (established as code, counted over the PAL_B images); a copy of the return stub (``0xffadbc50``) and the sibling arm of one restore exit (9.68 ``0xff988550``) end in ``rfi`` instead (established as code). That the word acts as ``rfi`` is inferred (chips ``software/firmware/snprom/itanium-family-0x20.md``, section "Every other use of the word", at ``f40b3ebd``). The first stop of both types is at 9.68 ``0xff9b4ef0`` (1.14 ``0xffa7f620``), where PAL has set ``cr.iip`` to the next bundle, ``cr.ipsr`` to ``psr.bn`` alone and ``cr.ifs.v`` clear, so control continues there with interrupts and collection off. Against: what the real word does beyond ``rfi``, and why PAL sets ``msr[258]`` bits around some uses, are unknown, and the model leaves any such effect out. Whether ``msr[759]`` bit 1 or ``msr[640]`` bit 0 matter is unknown. Madison types ignore ``cr.ifs`` for this word.
     - A trace of the word on a 9000-series part, or Intel's PAL description.
   * - On a Montecito-class CPU type an FP load that stays inside one aligned 16-byte block takes no Unaligned Data Reference fault with ``psr.ac`` clear, as on a Madison; on an uncached page the 8-byte rule stays, and a load across the block still faults
     - ``arch/mmu.c``
     - Approximation. For: PAL_B 1.14 ``0xffa99990`` (9.68 ``0xff9cfbd0``), in PAL_TEST_PROC with ``psr.ac`` clear, does ``ldfd f7=[r39]`` at byte 1 of a 16-byte block and treats a fault there as an unexpected interruption, which parks the CPU at PAL_B + ``0x7100``; the same test requires a fault for one at byte 9 (established as code); that Itanium 2 lets a 4-byte or 8-byte FP load be unaligned within 16 bytes is the reference manual, 251110-003 section 5.5 p. 42, and that a 9000-series part does the same is inferred from the PAL (chips ``devices/montecito/README.md``, section "Unaligned FP loads"). Against: no Montecito document states the window, so what the part does for FP loads other than ``ldfd``, for stores, and on an uncached page is taken from Itanium 2 and from the Madison rule. Stores keep their 16-byte window. Madison types are unchanged.
     - A Montecito or Montvale manual page that states the unaligned FP window, or an ``ldfd`` at byte 1 on a part.
   * - On a Montecito-class CPU type, always, each CPU has two small RAM ranges: ``0xf00000000`` to ``0xf00000247`` and ``0xf10000000`` to ``0xf10000387``. An L3 tag write (command bits 63:48 ``0x8306``, MSR 521 state in bits 2:0, tag in bits 53:24, line in MSR 520) with a non-zero state whose address (tag shifted left 20, plus the index in MSR 520 bits 12:0 times 128) lies in a range remembers the line; a data write (``0x8304``) to a remembered line copies 16 quadwords from MSRs 576 to 579, 584 to 587, 592 to 595 and 600 to 603 to that address, cut at the range end; a tag write with state 0 forgets the line. A load in the range returns what was copied, else 0; the rest of the page still takes a bus error
     - ``arch/cache-array.c``, ``cpu.c``
     - Approximation. For: PAL_B 1.14 ``0xffa81610`` (9.68 ``0xff9b71c0``) installs sets 0 to 4 with tag ``0xf000``, maps a 256 KB page at ``0xf00000000`` and loads up to ``0xf00000247`` (the chips page says ``0xf00000207``, but the PAL_B 1.14 loop at ``0xffa81890`` to ``0xffa818c0`` reads ``0xf00000240`` with its second pointer), and 1.14 ``0xffa81260`` installs sets 0 to 7 with tag ``0xf100``, loads ``0xf10000000`` to ``0xf10000387`` with data translation off and removes the lines; the loaded values are never used, no other constant address in 1.14 names either range, and the index and way fields, the data and tag commands and the tag fields are read from the code (established); that the array is the L3, that the tag is address bits 49:20 and what state 2 means are inferred (chips ``devices/montecito/README.md``, section "The L3 lines PAL_B installs before memory"). Against: the arrays are not modelled, so the ranges exist from reset and not only after PAL_B installs a line (smaller than gating them), a read of a tag or data line is not served from them, tag parity, the way, and the state beyond zero or not are ignored, the lines are per CPU but not tied to the L3 ways of PAL procedure 520, a removed line keeps its bytes, and a computed address outside the ranges, which a static search cannot show, would take a bus error. Why PAL does this is unknown. Madison types have no such ranges.
     - A PAL trace of the loads and their consumers on a 9000-series part.
   * - On a Montecito-class CPU type MSR 1163 reads the virtual clock in nanoseconds divided by 10, a monotonic count that also runs while the CPU is halted
     - ``arch/system.c``
     - Approximation. For: PAL reads MSR 1163 through the MSR 1167 index protocol and spins until it has advanced 100000 after a change of MSR 1171 and 30000 after a later one (PAL_B 1.14 ``0xffa86230`` and ``0xffa86630``, 9.68 ``0xff9bc5f0`` and ``0xff9bcd92``), and the halt path adds the difference between a read before and after the halt word to a per-processor total, so it advances while halted; no constant-index write of it was found (established as code); that it is a free-running count and not the architectural resource utilisation counter is inferred (chips ``devices/montecito/README.md``, section "MSR 1163"). Against: the unit and rate are unknown, nothing in the PAL converts it to time or compares it with ``ar.itc``, and the rate here (``IA64_FREE_RUN_NS_PER_COUNT``) only has to let those delays end quickly. Madison types keep plain storage.
     - Reading MSR 1163 and ``ar.itc`` together on a 9000-series part.
   * - On a Montecito-class CPU type MSR 755 bit 16 reads 0 whatever was written; the other bits read back as written
     - ``arch/system.c``
     - Approximation. For: PAL_A sets MSR 755 bit 16 early and clears it on the way out (established as code); with it set, the thread whose MSR 763 bit 0 is 0 waits for MSR 616 bit 31 to become 1 and the thread whose bit is 1 sets it, so the handshake needs a second thread, which is how the PAL reads it (inferred) (chips ``devices/montecito/README.md``, section "MSR 616 bit 31"). The model has one logical thread per CPU and both read MSR 763 bit 0 as 0, so both would wait for ever; giving each core two threads with distinct MSR 763 bits would also need MSR 616 shared between two CPUs, a larger change. Against: the hardware does not skip the handshake, what a part with one thread per core does there is unknown, and the other readers of MSR 755 bit 16 were not all read, so PAL_PROC_GET_FEATURES, whose status takes MSR 755, may report a different bit than hardware. Madison types keep plain storage.
     - A PAL trace from both threads of a part, or the other readers of the bit.
   * - On a Montecito-class CPU type a read of MSR 432 that finds bit 0 clear returns the value as stored and takes the lock for the thread in MSR 763 bit 0, so later reads return ``1 | thread << 1`` until a write of 0
     - ``arch/system.c``
     - Approximation. For: PAL's wait loop (PAL_B 9.68 ``0xff9b0a70`` to ``0xff9b0b1c``, 1.14 near ``0xffa7a950``) reads MSR 432 and spins for ever when bit 0 is set and bit 1 names its own thread; its check (``0xff9b4760``) spins unless a later read returns ``1 | thread << 1``; every constant-index write stores 0 (established as code); that a read takes the lock is inferred, because nothing else explains a check that passes after only reads (chips ``devices/montecito/README.md``, section "MSR 432"). The lock is per CPU, which fits a model of one thread per core. Against: it rests on this code alone, a write other than 0 is plain storage, and the reset value and the scope beyond the two threads are unknown. A constant 1 here sent both PAL_B spins at ``0xff9b0af0`` and ``0xffa7a9d0``. Madison types keep plain storage.
     - Two reads of MSR 432 on a 9000-series part, the second from the other thread.
   * - On a Montecito-class CPU type MSR 684 bits 11:8 read 10; the other bits read back as written
     - ``arch/system.c``
     - Approximation. For: PAL_B 9.68 ``0xff9b25d0`` to ``0xff9b269c`` (1.14 ``0xffa7c850`` to ``0xffa7c91c``) loops until the field reads 10, pulsing bit 48 with bit 49 set when the field is below 10 and clear when above, and no write of MSR 684 changes the field (established as code); that hardware moves it one step per pulse is inferred (chips ``devices/montecito/README.md``, section "MSR 684"). Against: the register's meaning and reset value are unknown, so the model does not step it and reads the target at once, and whether it is per thread or per core is unknown. Madison types keep plain storage.
     - An Intel document naming the register, or a read of it on a 9000-series part.
   * - On a Montecito-class CPU type MSR 1182 bit 4 reads 1 whatever PAL wrote, so each CPU is one core
     - ``arch/system.c``
     - Approximation. For: PAL_B 1.14 ``0xffa7b73c`` to ``0xffa7b74c`` (9.68 ``0xff9b165c``) skips the meeting of the two cores of a socket on MSR 1180 bit 21 when MSR 1182 bit 3 or 4 is set, and LOGICAL_TO_PHYSICAL reports two cores only when both stay 0 after PAL writes them (established as code); that bit 4 means core 1 is disabled is inferred (chips ``devices/montecito/README.md``, section "MSR 1180 and MSR 1182"). The model has no second core to run the meeting, and a CPU that is not paired would wait for ever. Against: the other bits are plain storage, and a real part reports two cores. The alternative is two cores sharing MSR 1180 and MSR 1166 with bit 15 of the MSR 1167 self-read set on core 1. Madison types keep plain storage.
     - A trace of both cores of a socket through the meeting, or MSR 1182 read on a part.
   * - On a Montecito-class CPU type MSR 1176 bit 17 reads 1 and bits 20:19 hold the slice from ``sapic-id`` bits 8:7: bit 20 is slice bit 0 and bit 19 is slice bit 1
     - ``arch/system.c``
     - Approximation. For: PAL_B 9.68 (``0xff9b481c`` to ``0xff9b4acc``) and 1.14 (``0xffa7ecec`` to ``0xffa7f0fc``) build ``r33`` bits 2:1 from bits 19 and 20 when bit 17 is set, and the SHub 2 SAL swaps them into ``cr.lid`` bits 24:23 when the processor-type word reads 0, so slices 0 and 1 read ``0x20000`` and ``0x120000`` and get ``cr.lid`` 0 and ``0x800000`` (established as code; chips ``devices/montecito/README.md``, section "The processor id in r33"); in the model's Debian 7 logins of both types the two processors' ``cr.lid`` read 0 and ``0x800000`` (``ia64-montecito-land-2026-12-31``). Against: what a part holds in bit 17 and in bits 20:19, and what the processor-type word reads beside one, is unknown. Madison types keep plain storage and take the slice from MSR 1559.
     - MSR 1176 and ``0x2_2011_0010`` read on a 9000-series part in an Altix 4700, or ``cr.lid`` of its second processor.
   * - On the 400 MT/s Montecito-class types MSR 1176 bits 31:28 read the multiplier code PAL forms the ITC ratio from, and bits 26:22 read 0: 2 on ``montecito-9010``, ``-9030``, ``-9040`` and ``-9050``, 1 on ``montecito-9015`` and 7 on ``montvale-9110n``, ``-9140n`` and ``-9150n``. The ITC of all but the 9015 runs at 400 MHz, and the 9015's at 350 MHz
     - ``arch/system.c``, ``cpu.c``
     - Approximation. For: PAL_B 9.68 maps code 2 to 8 and code 1 to 7, and 1.14 maps code 7 to 8 (*established* as code), and 200 MHz times the multiplier over D = 4 is each of these types' modelled ITC; D = 4 is *inferred* from cpuinfo captures of 9140N machines (not known to be SGI's) and weaker for the Montecito; the bus clock of 200 MHz (400 MT/s) is what ``SH2_FSB_POWER_ON_CONFIG`` bits 63:60 = 0 decode to (*established* as code; chips ``devices/montecito/README.md``, section "Frequency ratios", ``e3ed10626a57``). The codes themselves are *inferred* from the PAL decode and Intel's published clocks, and none was read from a part; they depend on the bus as well as the part (chips ``cb8d48c075e5``, section "MSR 1176 bits 31:28 by part"). Against: where the bits come from on a part (reset straps or fuses) is *unknown*, and no run read the bus ratio of PAL_FREQ_RATIOS back (two read the processor and ITC ratios, ``ia64-freq-ratios-2027-01-01``). Types left at 0: the M parts (``montvale-9130m``, ``-9140m``, ``-9150m``, ``-9152m``) hold 4 only on a 667 MT/s bus, which needs another SHub field than the model's; ``montecito-9020`` and ``montvale-9120n`` run at 1.42 GHz, where the chips page has no code (*unknown*); the 533 MT/s codes (0 on the 9000s, 5 on the 9100Ns) need the SHub field for 533 MT/s (2), which the model does not supply; the Tukwilas have no source.
     - PAL_FREQ_RATIOS or MSR 1176 read on a 9050 and a 9140N, or the codes of the other types.
   * - On a Montecito-class CPU type, while MSR 616 bit 41 is set, a range tag write (MSR 522 command ``0x8406``, MSR 521 state 3, MSR 520 lines 0 to ``0x7ff``) puts 256 KiB of zero-filled RAM at the tag's address for one CPU, and clearing MSR 616 bit 41 drops it with no write-back
     - ``arch/cache-array.c``, ``arch/system.c``
     - Approximation. For: the SAL's table builder at ``0x1000000`` swaps entries in place on every CPU, so with one shared table each CPU reads the other's swap and faults, and the PAL asks for private memory there with PAL call 520 (chips ``53286ffc8a50``, ``devices/shub/shub2-to-shell.md`` section 4d); the command, the registers and the order of the writes are what a model boot of PAL_B 9.68 wrote (observed in a trace; the model reads them from the PAL's own writes). Against: that the range is private on a part is inferred; the L3 arrays are not modelled, the tag's parity bits and the data the PAL writes are ignored, the way size is always 256 KiB, and MSR 480 bits 17, 32 and 33, which the PAL also sets, are plain storage. The writes were read from model boots by instruction pointer: PAL_B 9.68 sets bit 41 at ``0xff971b40``, writes the range at ``0xff971f00`` and clears at ``0xff9724e0``, and 1.14 at ``0xffa3cab0``, ``0xffa3ce70`` and ``0xffa3d3a0``; PAL_A 7.46's copy of the call was not seen, the 1.14 register values were checked only for bit 41 and the ``0x8406`` command, and whether a second, nested enable occurs in these boots was not checked (``ia64-montecito-r7-2026-12-31``). Madison types keep their own rule above and ignore MSR 616.
     - A description of PAL procedure 520 for the Montecito PAL, or a read of the range on a part from two CPUs.
   * - On a Madison CPU type MSR 1632 to 1635 writes are accepted and discarded
     - ``arch/system.c``
     - Approximation. For: the firmware writes them and nothing reads them. Against: their function is unknown. The Montecito-class types keep plain storage: the scan of PAL_B 9.68 and 1.14 finds no constant-index access (*established* as the scan's result; 330 computed-index accesses per image stay unresolved, so that the family 0x20 PAL never uses them is *inferred*), and whether a family 0x20 part implements them is *unknown*.
     - A description of the registers.
   * - CPUID register 4 reports only the long-branch bit
     - ``cpu.c``
     - Inferred. See the processor identity section.
     - A register read from a Madison.
   * - The node's L1 chassis area (device 1, selector 1) and board information area (selector 2) are format-valid IPMI FRUs with every field empty
     - ``sgi-l1.c``
     - Approximation. For: the ColdFire handler's trace gives the window reply and the format, the PROM goes on with any valid area, and ``software/firmware/snprom/boot-sequence.md`` in the chips repository says the SHub's reader asks for the chassis area (selector 1) and then the board area (selector 2). Against: a real node serves its own manufacturing record, which no source holds. A read of any other selector still stops the guest as unsupported.
     - A capture of the node EEPROM, or the record's source.
   * - The ISP12160's firmware is not executed: the driver's microcode download is accepted and its mailbox and queue commands are answered at the register level
     - ``qlogic-isp.c``
     - *approximation*, reported at run time by every download command. For: the model has no vendor firmware and no public RISC specification, and the EFI driver and Linux's qla1280 only use the commands it answers. Against: any firmware-visible behaviour beyond those commands is not modelled.
     - A specification of the ISP's RISC core, or a trace of what the firmware does for each driver command.
   * - Bus configuration 1 bit 3 of the ISP12160 stores and selects nothing
     - ``qlogic-isp.c``, ``altix350.c``
     - *software expectation*: the EFI driver stores it, reads it back and restores it (``software/firmware/snprom/efi-qlogic.md`` in the chips repository, read from the driver binary), and what it does on this part is unknown. For: the EFI driver writes it and requires it to read back. Against: on the ISP1040 it selects the SXP bank, and the 12160 uses bits 9:8; what it does on the 12160 is unknown.
     - The ISP12160 data sheet's register description, or the EFI driver's later use of the bank.
   * - A little-endian host's DMA takes bytes in order with address bit 55 clear
     - ``sgi-pic.c``, ``altix350.c``
     - Inferred. For: the Altix drivers never set bit 55 and expect descriptors in order. Against: the PIC's own rule is from its big-endian MIPS hosts, and no source states the net lane rule for this host.
     - A PIC specification, or a trace of what the SHub does to inbound data.
   * - The SN2 L1 answers the PROM's version report (``100b``), which the real L1 leaves unanswered, with status 0
     - ``sgi-l1.c``
     - Approximation. For: the PROM parks without an answer. Against: what ended the wait on hardware is unknown.
     - A trace of the L1 around the report.
   * - The SN2 L1's plain replies (module word and type letter, slab, slot, partition, debug switches, sharing mode, maximum nodes, serial) and the processor-presence word
     - ``sgi-l1.c``
     - Inferred. The layout is from ``software/firmware/snprom/l1-requests.md`` in the chips repository and the values are those of one node. Against: a deployed L1 reads these from the board and its settings.
     - A capture of a real node's replies.
   * - DIMM serial presence detect is one chosen part, bank 0 only, and device 98 answers "absent"
     - ``sgi-l1.c``
     - Approximation. For: the PROM sizes 2 GiB from it. Against: the DIMMs and riser of a real 350 are unknown.
     - A capture of the node's EEPROM reads.
   * - Console input frames carry the last output index with no class bits; the display and event-subchannel requests are acknowledged and the L1 sends no events
     - ``sgi-l1.c``
     - Inferred from the PROM's receiver and the kernel's console driver; the display and event-subchannel acknowledgements are a software expectation, since the PROM's runtime takes exactly those replies. Against: the real L1 forwards typed input only in a pass-through mode and sends its own events.
     - A trace of the L1's console and event traffic.
   * - Link status bit 13 reads 1 when an XIO peer is linked to the node and 0 when none is, and the other bits of the register read as stored
     - ``sgi-shub.c``
     - Software expectation for bit 13: the PROM reads it as "an I/O brick is attached" and skips the node's I/O discovery when it is clear (chips ``devices/shub_ii/README.md``). The other bits of an empty port are *unknown*, and the model stores them (an approximation).
     - The register's definition, or a read of a real SHub with and without an I/O brick.
   * - The credit count reads 8, the bus clock select reads 0, the slice record reads 0, the slice-present word has an active bit per front-side bus that has a processor and a ready bit, and the directory result reads 0
     - ``sgi-shub.c``
     - Approximation. For: each is the smallest value the PROM's code accepts, and an Altix 350 with two processors reads 7 in the slice-present word, as the model does. Against: the others are not sourced as hardware values, and nor is the slice-present word of a node with one processor.
     - The registers' definitions or a trace of a real SHub.
   * - PIO write status reads idle, a lock read takes the lock, the memory test engine always passes, and the SHub identification word resets to NASID 0 and revision 3
     - ``sgi-shub.c``
     - Approximation. PIO writes complete synchronously, the lock rule follows the header's wording only, no failure is modelled, and the reset value is not sourced.
     - The registers' definitions or a trace of a real SHub.
   * - A flash file built with the PROM's variable area (the header at ``0x10``, records of 64 bytes from ``0x100``) is read as the PROM's own variables
     - ``initial-flash.c``
     - Inferred from the chips repository's reader notes, not measured. The text above has what single model runs showed and what stays unknown.
     - A capture of a real flash's variable area, or the PROM's writes to a blank one.
   * - The EFI variable store at ``0x100000`` to ``0x1fffff`` of a persistent flash is rewritten on every boot
     - the PROM
     - In a model run: sixteen 64 KiB blocks, each starting with ``vbrl`` and a block number, with a counter record appended on every boot.
     - A run that boots the same persistent file twice and compares the store.
   * - The PROM flash reports AMD manufacturer and device ID words ``0x0001`` and ``0x227e``
     - ``sgi-shub.c``
     - Inferred: the PROM keeps but never compares them.
     - A read of the real flash's ID.
   * - The reset window at ``0xffa00000`` reads the flash's array bytes whatever command state the chip is in
     - ``sgi-altix350.c``
     - Approximation. For: the PROM issues flash command cycles through the SHub window while it still fetches from the reset window, and a window that followed the chip's mode stops the boot with a bus error on the next fetch. Against: a chip in its autoselect or unlock state answers a read of its array with ID or status words.
     - A trace of a real board's fetches during the PROM's flash probe, or a read of the window while the chip is in autoselect mode.
   * - An II interrupt packet goes to the processor the pid in bits 19:4 of the matching ``SH_II_INT0_CONFIG`` or ``SH_II_INT1_CONFIG`` (``0x1_1000_0080`` and ``0x1_1000_0180``) names. Until the PROM has written that register the packet goes to the first processor; with one processor every pid names it
     - ``sgi-shub.c``
     - Approximation. For: the packet carries no processor field, and the PROM programs the two config registers with the pids of slice 0 and slice 2, so the register layout and the roles come from its stores. The config's fields are a *software expectation* from the PROM and kernel code (processor id, type, agent that must be 0, a 2 MiB base area, enable bit; the PROM writes type 0, base 0; chips ``devices/shub/interrupts.md``, ``7e7f3d68caf9``), and that delivery obeys them is *inferred*. Against: the model reads only the pid, and a pid no processor has stops the guest.
     - The II's behaviour for a config pid no processor answers, or a capture of a packet's delivery.
   * - SH_SCRATCH2 holds the node's identity after reset: rack in bits 34:26 (and rack >> 6 in 35:32), bay in 25:20, slab 0 in 18:16, partition in 15:8 and ``0x6c`` in 7:0, from the L1's ``rack``, ``bay`` and ``partition`` properties (``0x0410006c`` for rack 1, bay 1, partition 0)
     - ``sgi-sn2-node.c`` (gives the SHub the word at realize), ``sgi-shub.c`` (loads it at reset), ``altix350.c``
     - Approximation for the values: the mechanism and layout come from the shipped L1 firmware, the rack, bay and partition are a choice. The same properties give the L1's rack, bay and partition replies, so the two cannot disagree. The register is plain storage, so the SAL's later read-modify-write that sets bits 41:39 after the processor election keeps the identity fields.
     - A real node's rack, bay and partition, or a read of its SCRATCH2.
   * - The node's 16550 raises the transmit-empty interrupt again when the enable is written while it is already set and the transmitter is empty
     - ``sgi-shub.c`` (``sgi-shub-uart``)
     - Inferred from the PROM and the Linux console driver: the PROM's console code reads the interrupt status, then writes the enable back, and the kernel's next console chunk depends on the interrupt that write re-raises, since the driver's polling timer stops once the interrupt is granted. No datasheet or capture covers a same-value write. Without it the console stops after one 127-byte frame. The ``sgi-shub-uart`` device passes such a write to the 16550 as the enable with THRI clear, then the value, except while the divisor latch is open, when the offset is the divisor's high byte. The chip is not shown to be a PC16550D, and a real one may differ.
     - A trace of the node UART's interrupt line around an enable write, or its datasheet.
   * - A load from local compatibility space above 4 GiB (``0x1_0000_0000`` to ``0x7_ffff_ffff``, no node RAM or register there) completes with zeros
     - ``altix350.c``
     - Approximation. For: the address is a hole, and a real kernel (3.2's unwind-table setup) loads one byte from it and uses the value only as a table bound, so any completed value boots. Against: what the chip returns is unknown, and the PI's address-access error summary bit (masked by the PROM unless ``AttrCheck`` is set) is not set. Stores there still stop.
     - A trace of the chip's response, or the PI error summary after such a load.
   * - The IOC4's byte bus carries an M48T35-style time-of-day chip: 32 KiB of RAM at BAR 0 + ``0x80000``, the clock in the top eight bytes, time as host UTC (shifted by ``-rtc base=``) with the year stored as years since 1970
     - ``altix350.c``
     - Approximation for the part. The PROM's ``GetTime`` takes the chip path whenever its PCI scan finds an IOC4, and never asks the L1 for the time then. It probes the layout at run time and supports an M48T35-style and a DS1286-style map, and the IO9 owner's guide lists a time-of-day clock on the IOC4, but which part a real board carries is unknown. ``SetTime`` is not kept: writes to the clock registers are ignored, and the rest of the window is RAM. The RAM is migrated. A multi-byte clock field is read byte by byte, so a read that straddles a second can be torn. The 32 KiB window is not aliased above ``0x8000``: the PROM's probe at offset ``0xf7e0`` reads zero and logs a guest error, which the PROM tolerates.
     - A capture or parts list of the base I/O card's IOC4 byte bus.
   * - A PIC interrupt packet aimed at node memory, as the kernel's DMA flush aims one, stores its 64-bit data word (``0x10f`` for level 15) in the node's little-endian byte order
     - ``sgi-pic.c`` (``pic-rev3-shub-compat``)
     - Inferred. The 3.2 kernel's flush forces such an interrupt and waits for ``0x10f`` at the word, which only reads back if the word is stored in the processor's order. The SHub's real byte order for the data of an interrupt written to memory is not documented.
     - A trace of the data word a real node's memory receives, or the hub's interrupt-packet format.
   * - The IOC4's ATA channel is a programmed-I/O ATA and ATAPI bus on QEMU's memory-mapped IDE device, one register per word, with the drive's interrupt in bit 0 of the IOC4's other status word; the first two ``-drive if=ide`` drives are its master and slave. With no drive attached the task file reads as a floating bus (a byte ``0x7f``, the data register ``0xff7f``) and writes go nowhere, so the old IDE driver's probe ends at once. The IOC4's DMA block at ``0x140`` walks a table of big-endian 16-byte descriptors (an address word, a word of end-of-list flag ``0x80000000`` and a 16-bit length, where 0 means 64 KiB, *inferred* from the driver writing a 32-bit count whose bit 16 is the 64 KiB case) on the IDE core's DMA hooks; START and STOP control bits, a byte count for the device and the memory side, and a 128-byte end block are written back when the transfer ends
     - ``sgi-ioc4.c`` (``ata``), ``altix350.c``
     - *approximation*. The register map, the lane (a byte at the base of its word, the 16-bit data register at the base of word 0, as the PIC swaps lanes) and the interrupt come from ``devices/ioc4/ata.md`` in the chips repository and the public drivers. The DMA block's register map, descriptor layout and control bits are *software expectation*, from the public ``sgiioc4`` driver in Linux (what it writes, polls and reads back); no hardware document describes them. What the chip writes into the end block, what the two byte counts mean after an abort, and what a table fault does are unknown: the model writes the big-endian word ``0x80000000`` plus the bytes moved, counts the bytes in both counters, and on a fault sets the control ERROR bit and the memory-error bit (bit 1) of the other status word the driver clears by writing 3. Rated *approximation*. Whether the chip clears its status bit when the drive's status is read is unknown; here the line follows the drive's own request. The drive's interrupt level (bit 0 of the IOC4's other status word) is not in the migration stream. The block takes 32-bit accesses only: a byte, halfword or doubleword access is refused and logged like any other IOC4 register. An ignored write (a read-only word, a control bit other than start, stop and direction) and the timing word, which is only stored, are logged, as is every table, data or end-block fault. A table with no end flag in 256 entries stops (a model cap; the public driver's table is 256 entries on 16 KiB pages). A reset clears every DMA register, which no source describes (*approximation*). The registers and the engine's cursor are migrated, and the IDE core's retry path is expected, from reading it and without a run, to restart a transfer in flight from the start of its table on resume; the engine's callback is not migrated. The Altix CPU cannot be migrated, so no shipped machine reaches this, and no test exercises it.
     - A trace of a real transfer's end block and counters, or a description of the chip's error reporting and reset. The DMA block's registers are migrated whenever any is non-zero.
   * - The IOC4's INT_OUT register (BAR offset ``0x28``), with the ``attach-compat`` property, keeps its control bits and, in toggle mode (mode field 7), reads bit 31 as a square wave off the virtual clock, one half-period every 520 IOC4 clocks; the other modes read the stored value
     - ``sgi-ioc4.c``, ``altix350.c``
     - Approximation. The kernel's clock probe (``drivers/misc/ioc4.c`` in Linux, ``ioc4_clock_calibrate``) writes toggle mode and counts the output's level changes to measure the PCI clock. Against: how the real output behaves in the other modes, and the 520-clock period, which is chosen to give a plausible clock, are not sourced. Without the property the offset is unsupported, as on the MIPS machines.
     - A trace of the real INT_OUT output, or a description of its modes.
   * - SIO_CR (BAR offset ``0x20``) reads bits 7 and 8, the serial and ATA request-idle indications, set
     - ``sgi-ioc4.c``, ``altix350.c``
     - Bit 7 is a *software expectation*, polled until set (``devices/ioc4/registers-extra.md`` in the chips repository, ``7e7f3d68caf9``); bit 8's role is inferred from the public driver's name for it (``drivers/tty/serial/ioc4_serial.c`` in Linux). The model reports both set because nothing ever has a request in flight there. Rated *inferred*.
     - The register's description, or a read during DMA on a real board.
   * - The IOC4 (device 1) and the ISP12160 (device 3) drive PIC inputs 0 and 2 with their INTA; a card plugged into device 2 drives input 1. INTB to INTD follow the PROM's rule
     - ``altix350.c``
     - *software expectation* for the rule, *inferred* for the riser. The stock PROM (:src:`snprom-10.54-shub1`, SAL 5.04, SHA-256 ``51ccf9ad830b85ee6c88d6d73d2512322a86454e63db51c57454679283a34617``, loaded at ``0xffa00000``) routes the INTA and INTC of PCI device *d* to PIC pin *d* - 1 and the INTB and INTD to pin (*d* + 3) & 7, for devices 1 to 4 only, in its routine at ``0xffb6c460``; the rule is the same on every PIC bus, and the model wires INTA to INTD of devices 1 to 4 that way, joining the two lines that share an input with an OR gate so a level held by one is not dropped by the other. The SAL 4.43 image, which has no registry entry, has an identical body in a reading that has not been independently reviewed. The Altix riser's wiring is unmeasured on hardware. Device 2 holds no card of the base I/O board.
     - The PROM's per-device interrupt records (the input each device reports), or a capture of the PIC's interrupt-device register.
   * - A force-always write (``+0x180`` plus 8 per input) sends its interrupt packet whether or not the input is enabled. A force-with-pin write (``+0x1c0`` plus 8 per input) sends only for an enabled input that is high
     - ``sgi-pic.c`` (``pic-rev3-shub-compat``), ``altix350.c``
     - *inferred* for force-always (chips ``devices/pic/README.md``, the flush records): the kernel's DMA flush programs an input's destination to a node memory word, forces it and waits for the packet's value there, and never sets the input's enable bit itself (a software expectation about Linux). The PROM routine that builds the flush record is at ``0xffb6f4a0`` and makes no enable write, so the chip must send for a disabled input for the flush to work on hardware. Both kernels expect ``0x10f`` in a 64-bit word, low byte first. Force-with-pin on a disabled input is *unknown*, and the model sends nothing for it (approximation). The MIPS PIC models keep sending nothing.
     - A force write to a disabled input on a real PIC; for force-with-pin, any description of the pin gate.
   * - The node's 16550 console UART follows the stock 16550 core's rules: a 16-byte FIFO, the transmit-holding interrupt only when the FIFO is empty, the interrupt identification read clearing it, and a 115200 baud clock
     - ``sgi-shub-uart.c``
     - *inferred*. The firmware and the Linux console driver run on it, and ``software/firmware/snprom/l1-requests.md`` in the chips repository describes the behaviour the console code relies on without naming the part. The real part, its FIFO depth and its clock (the notes call the clock unknown, 12 MHz weak) are not known, and no qtest would fail if the FIFO depth or the clock changed.
     - A datasheet or capture of the node's console UART.
   * - A console chunk the PROM accepts after the interrupt handler's transmit-ready report and before its transmit-interrupt disable stays in the PROM's frame buffer, unsent, until the next console request or received byte
     - ``sgi-shub-uart.c``
     - *established* for the PROM's code, *inferred* for a real node. The PROM's transmit-off call takes the console and link locks, clears the slot's want-mask bit and, when the mask is zero, IER bit 1. It never reads the send position or length, and no lock spans the caller's decision to turn transmit off; bytes leave only from the status loop (chips ``software/firmware/snprom/l1-requests.md``, "The off call does not look for a pending frame (established)", revision ``e78d1ab9a94c``). The Debian guest's console driver (observed kernel 3.14-0.bpo.1-itanium; the source read was 3.14.12) reads the status before it takes the port lock, so a second processor's chunk can slip in between. In 8 runs of the Altix 3300 with that guest on a loaded host, 2 stopped at a half-written ``login:`` prompt until a byte arrived. The trace shows the status read and IER 3 to 1 on processor 0 with the chunk's IER 3 to 3 on processor 3 between them, then no data-register write. The model adds no rule of its own, so a real two-processor node has the same window. Against: the window's width on a real node is unknown, and the model's PROM calls take longer than the part's (unmeasured). The Altix 350 at two processors stopped in 4 of 10 launches of that guest and the Altix 330 at two processors in 11 of 74 (three build and disk configurations, on a loaded host). The five 330 stops whose UART accesses were traced show the sequence above, and the other six were not traced. The 330 at one processor did not stop in 10 launches. After the commits that stop ``mov psr.l`` flushing the TLB for mode bits and that return early from the cache-array load hook, the window on the 330 at two processors fell from a median of 0.52 ms to 0.19 ms and 0 of 16 starts stopped, against 8 of 15 before (same harness; 16 starts do not exclude a rate of several percent). The Altix 350 was not measured again. The Bx2's window is 0.29 ms and 3 of 16 starts still stop, because its eight processors wait on QEMU's big lock for the SHub registers (:ref:`altix3000`, "Open"). How wide the window is belongs to the model; the sequence does not.
     - A trace of a real node's UART around the transmit-off call.
   * - A forced PIC packet is delivered 1000 ns after the force write, not in the same instruction
     - ``sgi-pic.c`` (``pic-rev3-shub-compat``), ``altix350.c``
     - *approximation*. A guest that forces an input from its interrupt exit, as the SN2 kernels do, would otherwise take the interrupt again before it ran another instruction. The value is a choice and the real flight time is unknown. Forces in flight migrate with the PIC.
     - A trace of a force write and the resulting interrupt on a real node.
   * - SH_EVENT_OCCURRED bit 20 latches a rising edge of the node UART's interrupt line, sends one message, and an acknowledge through the alias clears it even while the line is still high (no re-latch)
     - ``sgi-shub.c``
     - *approximation*. For: it is an edge latch, one message per setting, which is what every kernel we run needs. The chips notes (``software/firmware/snprom/l1-requests.md``, the Linux 2.6.18 and 2.6.5 subsection, revision 809eb279bb54) read the public kernel source: from 2.6.x the interrupt entry acknowledges first (reads the register, writes every pending bit in the mask to the alias), runs the driver handlers, and then ``sn_end_irq`` reads the register again and sends itself a fresh message if bit 20 is set. A re-latch on an acknowledge with the line still asserted therefore loops until something clears the UART source. On 2.6.18 the console driver, whose handler reads the console status first, registers last, after ``snsc`` and ``mmtimer``; the handlers registered before it on that vector do not read the console status, and whether the PROM's interrupt-router status call drains the UART is unread. So a re-latching UART has nothing known to clear it in that window, which is the *inferred* mechanism for a guest stalling before ``SGI Altix RTC Timer``: it is derived from mainline 2.6.18 source and was not seen in a run, and the RHEL tree itself was not read. The notes also say 3.2.78 has no end hook and never re-checks the bit, and that 3.4 and later drain in the handler; those two and the 2.6.5 reading come from the notes and were not independently confirmed (*inferred*). The model's rule suits CentOS 4.7 (2.6.9), RHEL 5.11, SLES 9, and the Debian 7 guest's 3.14 kernel, which reach a login in our runs. Against: no source line gives the re-latch rule, so the real chip may behave differently. A source left asserted and undrained stays quiet until it drops and rises again; no kernel here relies on that. Whether the real bit is a latch or a sticky level is unknown (chips ``devices/shub/interrupts.md`` agrees: Linux works with either).
     - The SHub's event semantics for the UART source, or a trace of the real bit after an acknowledge with the line still high. A run of the RHEL 5.11 guest with a re-latching build that logs the alias write, bit 20, IIR and IER per message at the stall would confirm the loop.
   * - The IO9's NIC is a BCM5701 at PCI device 4, its INTA on PIC input 3, present only when a ``-nic`` names the model (``-nic user,model=bcm570x``)
     - ``altix350.c``
     - *inferred*. The model reuses the BCM570x device the Origin 350's IO9 uses, at the device and PIC input that board's model gives it (input = device - 1). The evidence for a BCM57xx on this board is that the SLES 9 kernel builds the ``tg3`` driver, the PROM carries a Tigon 3 builder for its configuration records, and the Origin 350's IO9 capture shows ``14e4:1645`` at window 4. The part is a BCM57xx, modelled as a BCM5701. The Altix 350's slot is unmeasured.
     - The PROM's per-device interrupt record for the NIC, and a read of the real board's MAC.
   * - The NIC's station address is ``08:00:69:E1:``\ *emu-id >> 4*\ ``:``\ *(emu-id & 15) << 4* from the machine's ``emu-id`` property (0 to 4095, default 0), or the ``mac`` property when given; a ``-nic`` with a different ``mac=`` is refused, as on the Origin 350's IO9. The machine takes only ``emu-id`` and ``mac`` and refuses ``serial`` and ``hostid`` as unknown properties, because no guest here reads a host id. It resolves the identity as the text family, whose explicit ``mac`` need not start with 08:00:69 (the address family requires that, for IRIX's host id)
     - ``altix350.c``, ``board-mac.c``
     - *approximation*. For: the project's identity rule (see :ref:`sgi-identity`) gives each run a stable address in the block reserved for the emulator, so two guests do not share one generated address. Against: no source gives an Altix 350 address. The ``08:00:69`` prefix is the rule's and not a measurement of this board, and ``mac`` is not required to carry it.
     - A read of a real board's NIC address.
   * - An unclaimed PIC type 0 configuration read completes with all ones
     - ``sgi-pic.c``, ``altix350.c``
     - Approximation. For: the PROM does a protected four-byte read of each slot and survives either vendor ``0xffff`` or a contained machine check (a *software expectation* from the PROM code, chips ``devices/pic/README.md``, ``7e7f3d68caf9``). Against: what the PIC returns is *unknown*; software expects a bus error with status bit 11 (PCI) or 34 (PCI-X) latched, and all-ones sends the PROM down a different path (the slot is marked in its valid-device mask). The machine-check route is SAL_B+0x20, then ``0xffa01080``, ``0xffa02ff0``, ``0xffa07230``; the PAL tests MSR 1640 bit 56 and takes its error exit (``r30`` 2) when clear (chips ``software/firmware/snprom/smp-and-timers.md``). The other MSR values it reads on that path are *unknown*, so a delivered machine check stays unmodelled.
     - A trace of what the PIC returns for an empty slot, or the MSR values (1640 and the others the handler reads) a PIO bus error latches.
   * - A write to ``SH_SCRATCH1_ALIAS`` takes effect only while ``SH_SCRATCH1`` reads 0
     - ``sgi-shub.c``
     - Approximation. For: the PROM's election needs exactly one winner among the processors, and it writes the alias, then reads ``SH_SCRATCH1``. Against: how the pair relates in hardware (alias, latch or separate stores) is not known.
     - A read of both registers after two processors have written the alias on a real node.
   * - A block transfer finishes inside the control write and, with the notify bit set, writes 0 to the notification address
     - ``sgi-shub.c``
     - Approximation for the timing, inferred for the word. For: Linux's ``bte_copy`` polls the word for completion and the PROM clears it first. Against: the hardware's final status word and the transfer's duration are not documented, and errors, which reach the kernel through the CRB, are not modelled.
     - A trace of the notification word and the length register across a transfer on a real SHub.
   * - Write-only registers (``error_clear``, ``SH_JUNK_BUS_TIME`` and the others the page lists) accept any write and ignore it; reads are refused
     - ``sgi-shub.c``
     - Approximation. For: the PROM only writes them, with zeros, masks or all valid bits. Against: their effects are not known, and nothing here clears.
     - The registers' definitions with their write semantics.
   * - The error, mask and alias words the PROM writes at set-up (blind cells) reset to the header's values and read back what was written, except that a one written to an alias or a first-error word clears its bit, an alias reads as its register, and pulse, arm and undefined bits read 0
     - ``sgi-shub.c``
     - Inferred: the exceptions rest on an unpublished read of an Altix 350 at the EFI shell (:doc:`shub`), the rest on the header. For: the PROM sets bits in them by read-modify-write. Against: no error sets a bit here, and the header's reset values are the only source.
     - A trace of the registers' behaviour, or their definitions.
   * - The I/O interface registers the PROM sets up (``iio_*``) are stored 64-bit cells that read back what was written, except the undefined bits of the big window entries and the overflow count of the PIO request blocks
     - ``sgi-shub.c``
     - Approximation. For: the PROM writes them and reads some back. Against: the access protection, the CRB words and the performance counters have effects that nothing here applies.
     - The I/O interface register definitions with the effects of each field.
   * - A store to the unnamed register at ``0x1_1005_0608`` raises a PIO write error and latches the address
     - ``sgi-shub.c``
     - Approximation. For: the PROM's self-test expects that write to fail and reads the error status, and the header names the latch fields. Against: no register is named there and what the chip does is not known.
     - A trace of the self-test's status reads on a real SHub.
   * - A PIC bus master's request to node memory is accepted when the widget's inbound access bit is set and the NASID names the node, and refused otherwise
     - ``sgi-shub.c``
     - Inferred. For: Linux and the PROM's own DMA reach memory this way. Against: no SHub specification gives the I/O interface's address decode, and what a requester sees from a refused request is not known.
     - A SHub specification, or a trace of a refused inbound request.
   * - A CPU write to the reset window at ``0xffa00000`` is refused
     - ``sgi-altix350.c``
     - Approximation. For: the window is a read view of the flash array bytes, so a write has nothing to act on. Against: on a real board a write there may be a flash command cycle, as it is through the SHub window. A flash programmed through the SHub under code the CPU is running from the window takes effect: the ``flash-program-reaches-running-code`` qtest shows the new instructions run under TCG, and fails if the flash model's translation-block flush is removed. Only a program is tested, not a sector erase.
     - A real board's behaviour for a store to the window.
   * - A processor access that fails (a refused load or store, a failed fetch, the IA-32 transition) is a checkstop of the CPU, not a machine check
     - ``target/ia64``
     - *approximation*. For: the PAL's machine-check handler branches on MSR values (1640 bit 56, about ten MSRs) that no source gives for a bus error, so any delivered check would be a guess, and a guest that cannot recover is stopped visibly instead of running on with wrong data. Against: an error a guest could recover from would panic the VM instead. The PROM's own path (PALE_CHECK, SAL function 1, ``PAL_MC_RESUME`` for a contained check in a registered no-fault range) is a *software expectation* from the chips notes, with the entry address *inferred*.
     - A capture or document of the MSR values (1640, 1558, 1417) a PIO bus error latches, or a trace of the PROM's PALE_CHECK path on a real board.

Tracing SAL calls
-----------------

``-trace ia64_indirect_call`` logs every indirect ``br.call`` with its
target and ``r32`` to ``r35``, the callee's first four inputs, and
``-trace ia64_br_ret`` logs each ``br.ret`` with the return address and
``r8`` to ``r11``. A call is paired with the first return to its call
site's next bundle. The SAL entry
point is the second address of the SAL system table's entry point record, and
a SAL call is a call to it whose ``r32`` is the service index. The event is
off unless selected, and a running guest makes millions of such calls a
minute, so filter the log as it is written (for example through a FIFO read by
``grep``) or switch the event on with the monitor's ``trace-event`` only
around the operation of interest.

Running it
----------

A PROM boot to the EFI shell, with the console on the terminal; ``prom.bin`` is
the stock SHub 1 PROM image:

.. code-block:: shell

   qemu-system-ia64 -M altix350 -m 2G -bios prom.bin \
       -display none -serial stdio

A fuller machine: two processors, a disk on the ISP12160, an IDE CD-ROM on the
IOC4, a persistent 8 MiB PROM flash image and a BCM5701 network adapter:

.. code-block:: shell

   qemu-system-ia64 -M altix350 -m 2G -smp 2 -bios prom.bin \
       -display none -serial stdio \
       -drive if=none,id=d0,file=disk.img,format=raw \
       -device scsi-hd,drive=d0,bus=scsi.0,scsi-id=1 \
       -drive if=ide,file=cd.iso,media=cdrom,readonly=on \
       -drive if=pflash,file=flash.img,format=raw \
       -nic user,model=bcm570x

The same flash as a catalogue store, created by the tool and bound by name,
with no ``-bios``:

.. code-block:: shell

   qemu-sgi-machine-init --machine altix350 --boot-prom prom.bin \
       --prom-variable NoACPIIO=1 vm0
   qemu-system-ia64 -M altix350,node0-flash=node0-flash -m 2G \
       -blockdev driver=raw,node-name=node0-flash,file.driver=file,file.filename=vm0/node0-flash.raw \
       -display none -serial stdio

.. _altix350-sn2-node:

The SN2 node
------------

``sgi-sn2-node`` builds one node: a SHub, up to two processors, a memory
region the board gives it, and the PROM flash and, for a SHub 1, the junk-bus
16550. Its ``shub-type`` picks the generation: ``sgi-shub`` (the default) or
``sgi-shub2``, described :ref:`below <sn2-node-shub2>`. The PIC riser, the L1
and any cable belong to the board or brick and are not part of the node.

A machine reset clears the node's memory (an *approximation*). The stock SHub 1
PROM zero-fills each bank when it initializes memory (*software expectation*:
chips ``devices/shub/memory-init.md@a889454f4``); the model accepts those engine
operations without running them, and clears at reset instead. The stock SHub 2
PROM zero-fills each bank in its "Initializing memory" step (command ``0x30``,
pattern 0) and never checks the result (*software expectation*: chips
``devices/shub/shub2-memory-test.md@42a1d16c1``, section 4). The model clears on
both generations. That memory initialization on hardware leaves DRAM zeroed is
*inferred* for both. The clear runs in the reset hold phase, before any CPU
runs again, and touches node RAM only, so the cache-as-RAM window at
``0x100_0000`` (the PAL's table, held in the cache array) is not affected.
Tests: ``/sgi-altix350/reset-clears-memory`` covers SHub 1 at machine level, and
``/sgi-sn2-node/reset-clears-memory`` at node level.
``/sgi-altix4700/hard-reset-clears-node-memory`` covers SHub 2 at machine
level: a store of 1 to the hard reset register, then node RAM read back as 0.

On a Linux host, anonymous RAM is cleared by giving its pages back to the host,
which also releases pages a ``prealloc=on`` backend had committed (in a model
run: about 51 MB resident after start-up with ``prealloc=on``, in an earlier
review; the release at reset was not measured). Any other RAM is zeroed with
``memset``: a file-backed backend (``share=on`` or ``off``), shared anonymous
RAM, and any RAM on a host that is not Linux, where giving pages back does not
zero them. Power-on does not zero RAM that needs ``memset``. A file-backed
backend therefore starts with its file's contents, and a reset overwrites a
``share=on`` file with zeros. ``qtest``
``/sgi-altix330/reset-clears-private-file-memory`` and
``/sgi-altix330/reset-clears-shared-file-memory`` check a byte near the start
and the last byte of the file; the ``memset`` path was not run on a macOS or
Windows host.

The cost of ``memset`` is deferred, not avoided: the first guest ``reboot`` or
``system_reset`` zeroes all of the RAM and so commits it. A 16-module Altix 350
would commit 32 GiB. On Linux, a 2 GiB machine on shared anonymous RAM went
from 64 MB to 2.1 GB resident after one reset (in a model run). This hits
macOS and Windows hosts, which cannot discard, and any file-backed or shared
RAM. Mapping fresh pages over the RAM instead, as ``sgi-bedrock-md`` did before
it moved to sparse tables, is possible later. With ``-overcommit mem-lock=on``
QEMU prints "Failed to discard range" once per node at power-on and at every
reset, and the RAM is still cleared.

That each node has a flash of its own is *inferred*: every node's
processors fetch from their own SHub's reset window. A node takes its flash
from a bound store, and node 0 also from a ``-drive if=pflash`` drive as the
one-node machine does. The model gives a later node no such drive, an
*approximation*: no source says how a drive would name it.

Each node gives its processors one address view and its SHub one DMA view.
The shared space (``SGISN2Fabric``) holds only what every node reaches the same
way. Whether the hardware's decode makes the local windows and compatibility
RAM answer for the issuing node is *inferred*, and it is why the views exist.

.. list-table::
   :header-rows: 1

   * - Address
     - What the processors' view holds
   * - ``0x8000000000``, 32 GiB
     - the node's SHub local MMR window
   * - ``0x800000000`` plus NASID at bit 38
     - the node's SHub global MMR window, moved with its NASID
   * - ``0x3000000000`` plus NASID at bit 38
     - the node's own RAM, moved with its NASID
   * - ``0x10000000000`` and ``0``
     - the node's own RAM, local-memory and compatibility forms, fixed
   * - ``0xffa00000``, 6 MiB
     - the node's flash, read-only
   * - above 4 GiB
     - the compatibility hole, as on the one-node machine
   * - everything else
     - the shared space
   * - anything nothing above answers
     - the SHub's remote region, over the whole NASID space, at lowest priority

The NASID field is bits 48:38 and the cacheable space is address space 3
(a *software expectation*, from SGI's Linux v5.3 SN2 header; the decode itself
is *inferred*). The SHub's DMA view is the node's own RAM at the same
cacheable address over its own alias of the shared space, so a block transfer or inbound DMA to
the node's own memory never leaves the node (*inferred*: no source describes
the SHub's DMA path). A transfer to another NASID reaches that node's claim.

The processors' cacheable RAM alias and the SHub's DMA view both follow the
SHub's NASID (*inferred* from the SHub's address form, which carries the node).
After a guest writes NASID 2, RAM answers at ``0xb000000000`` and not at
``0x3000000000``, and a block transfer or inbound DMA needs addresses of NASID 2.
The PROM keeps the lone node at NASID 0 (*software expectation*, SAL 5.04).

The node links its processors to the SHub's slices, so an interrupt or IPI pid
selects the processor of the slice in bits 10:7 and ignores the low bits
(*inferred*: the SHub's per-node rule, :ref:`sgi-shub`). A pid whose slice has
no processor is refused and logged: with ``-smp 1`` only pids ``0`` to ``0x7f``
reach the processor, and with ``-smp 2`` pids ``0`` to ``0x7f`` reach the first
and ``0x100`` to ``0x17f`` the second. A ``SH_PTC_0``/``SH_PTC_1`` pair purges
the node's processors, as :ref:`sgi-shub` describes.

Memory claims
~~~~~~~~~~~~~

``SGISN2Fabric`` places one alias of each node's RAM in the shared space at its
NASID's cacheable address (``0xb0_0000_0000`` for NASID 2 and
``0x130_0000_0000`` for NASID 4) and moves it after every NASID write, reset and
state load. Every SHub resets to NASID 0 (*approximation*), so a claim is
enabled only while its NASID is unique among the nodes, a node without memory
included: with two nodes on one NASID, both claims are off and only each node's
own overlays answer (*approximation*). The claims are re-placed in each SHub's
reset, not in a separate step after every SHub has reset. The last SHub to reset
sees every NASID back at 0, so the state after a reset is the same. The PROM assigns
NASIDs 0, 2 and 4 in sort order (*software expectation*, SAL 5.04). The claims
give a processor reach into another node's RAM with no coherence directory, no
remote latency and no use of the routing tables the PROM writes
(*approximation*).

A claim is also off while every NUMAlink cable of its node is down
(*approximation*). The fixture and a machine set ``ni0-cable`` and ``ni1-cable``
on the node, which hands them to its SHub, and ``SGISN2Fabric`` listens for each
cable going down or up. A node with a cable up keeps its claim, and so does a
node with no cable at all, which is a lone node (*approximation*). The claim is
a shared-space alias and not a routed access, so a claim of a node that still
has a cable up answers an issuer that has none. The cut-off test reads the
cable alone and ignores the per-port link enable, so a cable that is up but
whose link the SHub has disabled keeps its claim while the register path is
refused (a limitation). With the claim off, a store to the node's cacheable
address is dropped, and logged under ``-d unimp``, and a load is refused
(*approximation*, as in the SHub's remote region). The node cut off still
reaches its own memory through its own overlays.

Remote registers
~~~~~~~~~~~~~~~~

The node maps its SHub's remote region (system bus MMIO 2) at offset 0 of the
processors' view, at priority -2, so an address equals its offset and the region
answers only what no other window does. That keeps the path a register access
to another node takes through the issuing SHub and the cables, so a down cable
refuses what the hardware would fail (*inferred*: no source describes the
path). The region does not move when a NASID changes: the SHub looks the NASID
up in its own map. The node holds no routing state of its own. Its
``ni0-cable`` and ``ni1-cable`` properties are set before realize; the node
hands them to its SHub, a SHub 1 or a SHub 2, and the fabric reads them through
the node. A SHub 2 node maps the same region (*inferred*: only the model's
code shows it, and the path's rating above applies). The Altix 350 builds SHub 1 nodes
only; the SHub 2 nodes are the Altix 4700's (:doc:`altix4700`).

.. _sn2-node-shub2:

SHub 2 nodes
~~~~~~~~~~~~

With ``shub-type`` ``sgi-shub2`` the node builds an :ref:`sgi-shub2` and takes
the address map from the address mode V, the property ``address-mode``, 0 to 4,
default 0. The NASID shift is ``40 - V``, the NASID has ``10 + V`` bits and
node memory is cacheable at ``NASID << (40 - V) | 3 << (38 - V)`` (*software
expectation*: the first-stage firmware and Linux form these; chips
``devices/shub/shub2.md`` section 1). The firmware adds a node offset of
``0x100_0000`` to that form to reach the data it keeps in node memory
(*software expectation*, the same section); the model's alias maps RAM offset 0
at the cacheable base, so with more than 16 MiB of RAM the offset lands on the
same RAM byte. What V is on a real chip is *unknown*, so the default is an
*approximation*. The local window is at ``0x2_0000_0000`` and the global
window, which the SHub moves with its NASID, at ``0x3_0000_0000 | NASID <<
(40 - V)`` (*software expectation*, Linux ``SH2_LOCAL_MMR_OFFSET`` and
``SH2_GLOBAL_MMR_OFFSET``). The node derives the shift from ``address-mode``
and has no property of its own for it; ``address-mode`` is an error on a SHub 1
node. The SHub 1's local-memory form has no SHub 2 source and is not mapped.

Own memory is also reachable at ``NASID << (40 - V) | 2 << (38 - V)``, address
space 2, which Linux calls AMO space (*software expectation*: the field value; chips
``devices/shub/shub2.md@a8a63c79``, the memory window). The PROM zeroes the
first four cache lines of the node's memory through it, in the uncached form
(*software expectation*: ``devices/shub/shub2-to-shell.md@a8a63c79``, step 7).
The model aliases RAM there and moves the alias with the NASID like the
cacheable form (*approximation*: AMO operations are not modelled; that the chip
serves a plain store there as a memory store is *inferred*, and its other
address space 2 behaviour *unknown*). A SHub 1 node has no such alias.

A NASID with more bits than V gives (1024 or more at V 0) is not a node
number the address mode can name. What is known about it:

- The PROM forms addresses as ``NASID << (40 - V)`` with no mask, and its
  node-id write keeps a fixed 14-bit NASID whatever V is (both *software
  expectation*: chips ``devices/shub/shub2.md@314cb1ac``, section 1 and the
  field notes of section 2). At V 0 a 14-bit NASID shifted by 40 reaches bit
  53, above the NASID field (*inferred*: arithmetic).
- The PROM's alias of a node's own memory at physical ``0x100_0000``, bit 63
  clear, takes no NASID (*software expectation*: chips
  ``devices/shub/shub2.md@314cb1ac``, section 1, the memory window).
- The PROM does not check V (*software expectation*: chips
  ``devices/shub/shub2.md@314cb1ac``, section 1). No source read shows a NASID
  range check in the SHub 2 PROM, but the node-id register has a
  ``RANGE_CHECK`` bit (bit 55) that the firmware sets in its interconnect
  phase, outside the reset path (*software expectation*:
  ``devices/shub/shub2.md@314cb1ac``, section 2), and what the firmware does
  with an out-of-range NASID is *unknown*. The pages on the L1's node-count
  request describe the SHub 1 PROM, and 4 nodes and 16 processors are the
  bounds it checks the node and CPU counts against (*software expectation*:
  chips ``software/firmware/snprom/l1-requests.md@809eb279`` and
  ``software/firmware/snprom/smp-and-timers.md@56167238``), and that PROM's
  node-id read accepts any value (*software expectation*: chips
  ``devices/shub/prom-reset.md@08c8955d``, row A30). The SHub 2 image's own
  limits are *unknown*.
- Whether the chip masks, refuses, wraps or aliases such a NASID is *unknown*.
  So is whether the PROM's alias at ``0x100_0000`` still works with it, and
  whether the SHub 2 still claims DMA for that memory (no page covers that
  block).

The model turns off the node's claim and the processors' cacheable-space and
address space 2 aliases of its own memory while the SHub holds such a NASID. The model's own alias of
that memory at physical 0 (RAM offset equals address, so it covers
``0x100_0000`` when the node's RAM is larger than 16 MiB; where the model puts
it is an *approximation*, the source shows only the use at ``0x100_0000``) and
the SHub's DMA view stay on (*approximation*, on the facts above). The limit is
that the chip's behaviour is a guess. The ``nasid-range`` test pins the claim
and the cacheable alias at V 0 and 2; no test reaches the DMA view.

The processors are slices 0 and 1 (*inferred*) and the second one's
``sapic-id`` is ``0x0080``. The firmware takes the slice from ``cr.lid`` bits
24:23 (*software expectation*: chips ``devices/shub/shub2.md@314cb1ac``,
section 3), and the ``sapic-id`` is an *approximation*, because how the
starting identity reaches the firmware is not read. A processor of a SHub 2
node keeps a write of ``cr.lid`` bits 31:16 (*approximation*: the requirement
comes from the SHub 1 PROM's node-id change and no SHub 2 source was read for
it; reading the SHub 2 PROM's node-id change would settle it).

The reset window is 12 MiB at ``0xff40_0000``, holding the image
given before realize, placed at its start and erased (``0xff``) past its end
(*software expectation* for the address and size, read from the image; where a
shorter image sits and the erased tail are an *approximation*, since real
images fill the window and the ``short-image`` test pins the model's choice).
The model makes the window read-only and refuses and logs a write
(*approximation*: no source shows the access type). The SHub 2 also builds the
16 MiB flash whose top 12 MiB the window shows (*software expectation*, chips
``devices/shub/shub2.md``; :ref:`altix4700-flash`).

Where the node departs from the design:

- The ``ni0-cable`` and ``ni1-cable`` links are properties of the node, passed
  to its SHub at realize, because an alias cannot point at two device types.
  The SHub 2 has its own NI0 and NI1 ports (*software expectation*,
  :ref:`sgi-shub2`), and the Altix 4700 cables them to its routers
  (:doc:`altix4700`).
- The test fixture ends a SHub 2 node's cables on a stand-in port rather than
  on the SHub 2's own ports, because the node's accessor for the SHub 1 returns
  none for a SHub 2 node and not because the SHub 2 lacks ports, so the cable
  tests prove the claims through cables the node holds, not through any SHub 2
  port (*approximation*).
- A NASID beyond V's bits turns off the claim and the cacheable alias, as the
  node's own check (*approximation*, as above).
- Realize drops the hub and UART children the node does not build, a workaround
  for the machine's check that every device is realized.
- The node's build selects ``SGI_SHUB2`` in Kconfig, since it embeds the SHub 2.
- The node derives the NASID shift from ``address-mode``; it has no property of
  its own.

Identity
~~~~~~~~

A node's ``SH_SCRATCH2`` reset value carries rack, bay, slab and partition and
ends in ``0x6c``, the byte the PROM requires (*software expectation*). Slab 1
with rack 1, bay 1 and partition 0 is ``0x0411006c``. Node B of a two-node
brick answering slab 1 is a *software expectation* of SAL 5.04, and that the L1
tells the nodes apart by link is *inferred*. The node therefore takes its slab
from one property and uses the L1 link of the same number.
A node with no processors lists no slice, so no interrupt is delivered to
another node's processor (*inferred*).

Tests
~~~~~

``tests/qtest/sgi-sn2-node-test.c`` runs on the ``x-sn2-node-test`` fixture:
three nodes, one processor on node 0, each SHub given its reset NASID by the
fixture. It checks that each claim holds its own node's RAM at NASIDs 0, 2 and
4, that both claims go when two nodes share NASID 2 or when node 0 shares NASID
0, that a block transfer into a node's own RAM lands while its claim is off,
that a block transfer reaches another node's claim, that a NASID write and a
reset move the claims, that a node without memory counts in the collision rule,
that the flash reset window and the compatibility hole answer, that every
node's ``SH_SCRATCH2`` ends in ``0x6c`` with its own slab and that an L1 link
answers as that slab, that a node with no processors lists no slice, and that a
processor runs from RAM that only its node's view holds. With
``cables=0-1:1-2`` joining nodes by their next free port, it checks that node
0's view reaches a cabled node's registers, that a refused store latches a PIO
write error at node 0, that the remote region follows the far node's NASID,
that a node's claim goes when its only cable goes down, comes back with it and
stays while any cable is up, and that a collision of NASIDs holds with cables.
On ``shub-type=sgi-shub2`` it checks that two SHub 2 nodes on a cable keep the
claim rules, that claims and a node's own memory sit at the address each V
gives (0, 2 and 4), that a NASID beyond V's bits is not claimed or aliased for
the processors, that an ``address-mode`` above 4 or on a SHub 1, an ``l1``, an
unknown ``shub-type`` and an image longer than the window fail to realize, that
the reset window answers at ``0xff40_0000`` and refuses writes, that a shorter
image sits at its start with the rest erased, that the second processor is
slice 1 at ``sapic-id`` ``0x0080`` (and a SHub 1's at ``0x0100``), and that a
processor reads back the ``cr.lid`` bits 31:16 it was given.

.. _altix350-multi-module:

Several modules
---------------

``-M altix350 -smp N`` builds one module for ``-smp 1`` or ``-smp 2``, and N / 2
modules joined by NUMAlink 4 cables for the larger counts: a ring of 2 to 8
modules, or, for ``-smp 32``, 16 modules on one router, the single plane. These
are the layouts the guide prints. Another count of processors is refused with
those counts. The dual plane has no processor count of its own. It is built
from modules (:ref:`sgi-composition`): sixteen ``altix350-module`` and two
``altix350-router``, the routers at module numbers 17 and 18, as
``/sgi-altix350/multi/dual-plane`` lists them with ``modules.N.type=`` and
``modules.N.at=``. ``-smp`` and ``-m`` are
totals: two processors and 2 GiB for every module of a ring or plane, one or
two processors for a single module. QEMU refuses ``-numa`` ("NUMA is not
supported by this machine-type"), since the PROM builds its own NUMA
description from what it discovers.

On an optimised build of trunk ``dca0136e336f`` the acceptance file of each of
these layouts reached the Linux login with nothing typed: rings of 1 to 8
modules, and the 16-module single and dual plane, whose console reported 16
nodes and 32 processors. The 16-module runs took about 83 minutes at host load
140 to 270 and went silent for about two minutes once or twice on the way,
in ``Starting udev``, recovering without input (evidence
``ia64-final-sweep-2026-12-31``). One start of the 7-module ring stopped at the
PROM's boot menu, its countdown not advancing, in a first attempt whose launch
command was broken and where nothing had been typed. Eight starts with correct
commands did not repeat it, and four 6-module control starts passed too
(``ia64-7module-menu-2026-12-31``), so it is 1 stop in 10 starts and its cause
is *unknown*.

Each module has its own flash store, ``node0-flash`` to ``node15-flash``.
Outside qtest a machine of several modules needs every store bound and
refuses ``-bios``, which fills one flash only, and ``-drive if=pflash`` beside
a bound ``node0-flash``. A qtest may start every module with an erased flash,
or node 0 from a pflash drive: an *approximation*, since no source says how a
drive would name a later module.

.. code-block:: shell

   qemu-system-ia64 -M altix350,node0-flash=node0-flash,node1-flash=node1-flash \
       -cpu madison-1600-3m -smp 4 -m 4G \
       -blockdev driver=raw,node-name=node0-flash,file.driver=file,file.filename=vm0/node0-flash.raw \
       -blockdev driver=raw,node-name=node1-flash,file.driver=file,file.filename=vm0/node1-flash.raw \
       -serial chardev:l1 -serial chardev:l1_node1 ...

``hw/mips/sgi/sgi-compose.c`` holds the cabling below, and the qtests compare it
with the printed tables. Only PROM boots of them are recorded, no guest.

A module adds its L1 and two NUMAlink 4 connectors to the single module. The
connectors are the SHub's two network interfaces: port 0, NI0, is the left
rear connector and port 1, NI1, the right (007-4660-002 Figure 1-27, printed
page 48). Each module is one node: its own SHub, two processors, 2 GiB, flash,
junk-bus 16550, IO9 riser and L1. When a ``-nic`` names ``bcm570x``, every
riser has a BCM5701 at device 4 with the station address offset by its module,
and the risers take the ``-nic`` options in module order; a riser past the
last ``-nic`` keeps its NIC with no network backend, its link down
(in a model run: the qtest starts three modules on two ``-nic`` and finds three
NICs). Without a ``-nic`` no riser has one, as on the single module. QEMU
allows eight ``-nic`` options, so a 16-module layout has at most eight backed
NICs. Each riser also takes the next ``-drive if=ide`` channel (index ``2n``
and ``2n+1`` for module ``n+1``), and gives its ISP12160 the next two buses
(``scsi.0`` and ``scsi.1`` for module 1, ``scsi.2`` and ``scsi.3`` for module
2). Module 1's PCI buses keep the one-module machine's names
(``pic-head-0.0``), and module ``n`` after it has ``pic<n-1>-head-0.0``. Its
L1 takes the next ``-serial`` line, and a node sits alone on its L1: slab 0 on
that L1's one link. That the slab is the node's position in its module's node
list is *inferred*. The L1 and ``SH_SCRATCH2`` name module ``n`` as rack 1,
bay ``n``, the catalogue's module number: a model choice, an *approximation*,
since no source gives the module identifiers of a cabled system. Each SHub
resets to NASID 0 and the PROM numbers them (*software expectation*), so until
then every claim collides and only each node's own memory answers, as
:ref:`altix350-sn2-node` describes.

Rings
~~~~~

007-4660-001 draws one ring for each size from two to eight modules (Figures
2-5 to 2-11, printed pages 75 to 80), calls them "some examples" and states no
rule. ``n.p`` is module ``n``, port ``p``. Every figure uses each port once, so
a ring needs no router and its SHubs pass requests through. Each wiring is
*established* as the guide's drawn example, read from its figures in the chips
repository's ``platforms/sn2/altix-350.md`` (``7e7f3d68caf9``) and not independently
reviewed. The
catalogue records each size's cables as drawn, because the two- and four-module
layouts differ from the pattern of the others.

.. list-table::
   :header-rows: 1

   * - Modules
     - Figure
     - Cables
   * - 2
     - 2-5
     - 1.0-2.0, 1.1-2.1
   * - 3
     - 2-6
     - 1.0-3.1, 1.1-2.0, 2.1-3.0
   * - 4
     - 2-7
     - 1.0-2.0, 1.1-3.1, 2.1-4.1, 3.0-4.0
   * - 5
     - 2-8
     - 1.0-3.1, 1.1-2.0, 2.1-4.0, 3.0-5.1, 4.1-5.0
   * - 6
     - 2-9
     - 1.0-3.1, 1.1-2.0, 2.1-4.0, 3.0-5.1, 4.1-6.0, 5.0-6.1
   * - 7
     - 2-10
     - 1.0-3.1, 1.1-2.0, 2.1-4.0, 3.0-5.1, 4.1-6.0, 5.0-7.1, 6.1-7.0
   * - 8
     - 2-11
     - 1.0-3.1, 1.1-2.0, 2.1-4.0, 3.0-5.1, 4.1-6.0, 5.0-7.1, 6.1-8.0, 7.0-8.1

Whether the PROM's crawl discovers these wirings is *unknown*; the two-module
boots under Open below show node 0 at ``Shell>`` and node 1 stopping earlier.

Sixteen modules
~~~~~~~~~~~~~~~

The guide prints router cable tables for 16 modules only, so layouts of 9 to 15
modules are neither recorded nor modelled. The two printed layouts use
NUMAlink 4 routers of eight ports, connectors A to H being ports 1 to 8, and
modules paired on NUMAlink 0: 1 with 5, 2 with 6, 3 with 7, 4 with 8, 9 with 13,
10 with 14, 11 with 15 and 12 with 16. Each router is an ``sgi-nl4-router``
with an L1 of its own for its mailbox, named by its place in the module list,
17 for the first router and, in a layout of two, the place that layout gives
(``/sgi-altix350/multi/dual-plane`` uses 18), a model choice like the module
numbers, with no console line since no processor runs behind it: that L1's
answers are a stand-in choice, an *approximation*, as :ref:`sgi-nl4-router`
describes. The router part is the one the PROM reads (``0x239``). That a router's pins make it an ordinary router is an
*approximation*, since no source gives them for either plane.

Single plane
    One router, its connectors A to H on the NUMAlink 1 of modules 5 to 12.
    Modules 1 to 4 and 13 to 16 reach it through their partner. The guide's
    tables and figures give this order and its page 69 prose reverses the ports,
    so the layout is *inferred* and the conflict is open.

Dual plane
    Router 1's connectors A to H go to modules 5 to 12 and router 2's to modules
    1 to 4 and 13 to 16, all on NUMAlink 1. All sixteen connectors are in use
    (Table 2-4, Figures 2-4 and 2-13, *established*), so that no cable joins the
    two routers and the planes meet through the module pairs is *inferred*. The
    pairs make cycles, so how the PROM's crawl and its loop detector treat
    them is *unknown*.

Memory is 2 GiB for each module, an *approximation* as for the single module,
so a 16-module layout asks for 32 GiB of guest RAM, and a host with less
memory refuses it (``Cannot set up 32 GiB of guest memory``) unless the RAM is
a ``memory-backend-ram`` with ``reserve=off``, which the qtest uses.

Open
~~~~

Two-module PROM boots, each a measurement of the tree named, none of a real
machine. All use the stock PROM (SAL 5.04, SHA256 ``51ccf9ad...4617``) written
into both flash stores by ``qemu-sgi-machine-init``, ``-M
altix350,node0-flash=...,node1-flash=...``,
``-cpu madison-1600-3m -smp 4 -m 4G``, no ``-nic``, and one boot at a time.

- A fast ``-O2`` build without ``debug_tcg`` or diagnostic patches,
  ``-accel tcg,thread=multi``, ``-d unimp,guest_errors``, host load 68 to 139
  when each boot started, 20 boots started by a driver script, one at a
  time. Node 0 printed ``Loading EFI`` and reached
  ``Shell>`` in 58 to 70 s in the driver's results for all 20, which classed
  none as a PAL fault, a halt in the PAL or a peer timeout (in a model run). No unpatched
  control was run. The node 0 and node 1 consoles were kept raw for boots 1 to
  3 only. For boots 4 to 20 the evidence is the driver's last-line fields:
  node 0's last console line was ``Shell>`` and node 1's the end of local I/O
  discovery. The full ``-d unimp,guest_errors`` logs of the 20 boots, 2.4 M
  approximation-warning lines each, were not kept, only a 17-line stderr tail
  of boot 1, so refused accesses during the boots are not shown either way.
  Both nodes print non-fatal EEPROM-read failure messages in the kept
  consoles, two lines each in all three boots: node 0 for NASID 0 in both,
  node 1 for NASID 0 and then NASID 2. Their cause is *unknown*. This is
  evidence for that build, not acceptance of the final stack.
- An older composition of the ring (three ALAT commits, two SHub commits and
  the earlier multi-module commit on an older base, default accelerator),
  20 boots at host load 107 to 631: 19 reached ``Shell>`` in 303 to 397 s and
  one took a PAL fault after 44 s (in a model run; evidence directory
  ``altix-stage12-alat-trial-20261122``). The same composition without the
  three ALAT commits took 14 PAL faults in 20 boots, all at one signature, and
  3 peer timeouts. With them, 80 boots stopped once both nodes' processor
  tests had passed and showed no PAL fault, so they say nothing about later
  stages (in a model run; ``diag-ia64-ring-residual-2026-11-23``).
- Older still, before the SHub read ``SH_LB_ERROR_SUMMARY`` as zero, one run
  stopped in node 0 on a bus error loading that register. With that and the
  slave node's RTC fix, three runs on older compositions ended twice in the
  PROM's fatal-error exit and once in a peer timeout (in a model run, host load
  about 200; those captures are not kept with this page).

Node 1's console ended after ``Discovering local I/O on nasid 2 ... DONE`` in
all 20 boots, with no ``Loading EFI`` or ``Shell>``, watched for 60 s after
node 0's ``Shell>``. What it does later was not observed. The chips
repository (``software/firmware/snprom/smp-and-timers.md``, revision
7e744a12) reads the SHub 1 PROM image as choosing one boot processor,
the present one with the lowest NASID and slice, and parking every other
processor in a polling loop before EFI: a *software expectation* for the
code. That this holds across both modules, so node 1 parks and prints no
shell, is *inferred*. What a processor that is not the boot master prints is
*unknown*, and so is what real hardware or a SHub 2 node does. No ring of more
than eight modules exists; the two 16-module layouts reach the EFI shell in a
model run (see below).

Boots on the build with the SHub values read from a real Altix 350
(:ref:`sgi-shub`), one of each, all with SAL 5.04 on an eight-processor host (in
a model run):

- The rings of two and four modules reached ``Shell>`` in 47 and 73 s. The PROM
  printed ``4 CPUs on 2 nodes found.`` and ``8 CPUs on 4 nodes found.``
- The 16-module single plane did not. All 16 modules finished their memory
  set-up, and the PROM then took its fatal-error exit, ``PAL reported a fault``,
  19 to 20 s in. The cause was the model's: ``PAL_TEST_PROC`` returned
  ``0x400080006``, whose bit 34 is the ALAT test's, because the store log dropped
  whole tables (see "ALAT" above).
- With that fixed, 16 modules still stopped in some boots at about 33 s, on the
  single plane and the dual plane, with ``cache_advert: timed out locking`` and a
  reset by the PROM. The first module to lock each router held it for 10 s, as
  long as the others wait, while it read the router's board record 11 times
  because it could not accept it. The L1 now answers with a record it accepts
  (:ref:`sgi-sn2-l1`), and each module's discovery ends in under 1 s. All ten boots
  since, five of each plane, printed ``32 CPUs on 16 nodes found.`` at 35 to
  39 s. The two left to run on
  reached ``Shell>`` at 388 s (single plane) and 398 s (dual plane).
- One module booted T2 Linux 26-svn (kernel 7.3.6) from a disk on the ISP12160
  to a login prompt, with both processors, the disk and the BCM5701 working.
- The ring of two modules booted the same disk to a login prompt.

Whether the PROM's discovery found the printed wiring is *unknown*.

Both 16-module layouts reach ``Shell>`` on node 0 in a model run, with the
router L1s reporting brick type ``D``. On a fast build with
``-d unimp,guest_errors`` and 32 vCPUs on 16 host CPUs (run 26 December 2026),
three dual-plane runs of three reached ``Shell>`` and one
single-plane run did (the other two single-plane repeats were not started, so a
single plane has been seen to boot once). Node 0 prints ``Found 18 objects (16
chipsets, 2 routers, 0 iochipsets)`` on the dual plane and ``Found 17 objects
(16 chipsets, 1 routers, 0 iochipsets)`` on the single plane, then ``32 CPUs on
16 nodes found.`` No console prints ``timed out locking`` and the model logs
no quiesce store. A traced dual-plane run shows each router L1 receiving ``0x0003``, ``0x0013`` and ``0x000e`` once each
and no ``0x0006``, and the router's lock taken and freed ten times. The Linux
kernel has not booted on the single plane. One attempt (26 December 2026) ended with the emulator exiting
with status 0 about 3.5 minutes in, after node 0 printed ``Switching to RAM and
testing CPU ... DONE``, without ``-d unimp``. Two later single-plane launches with
``-d unimp`` (one Linux, one PROM) ended the same way, on the processor self-test
failure tail: the model logged the firmware's store to
``SH_CRB_MESSAGE_CONTROL`` that the model refuses, from ``0xffaf5f20`` with ``b0``
``0xffaf5da0`` on one processor (CPU 9 and CPU 29), and the guest-panic request
that follows ends the emulator with status 0. The history words end ``0x4236c1fd``.
Read against the stock image, ``0x36`` is PAL_TEST_PROC starting, ``0xc1`` its
non-zero return and ``0xfd`` (-3) the code for a failed group (*software
expectation*, chips ``software/firmware/snprom`` at ``75b2422456eb``); which group failed
is *unknown*. Of ten single-plane launches run with ``-d unimp`` (nine PROM, one Linux), two
ended this way; the rest reached ``Shell>`` (host load average at launch 128 to 309).
The failure has not been reproduced on demand and a model change for it waits for
the group. Evidence directory ``ia64-multimodule-lane-20261224``, files under
``round6-planes``.

The dual plane booted the installed RHEL 5.11 disk to ``login:`` in a model run
(a fast build, 16 modules and 32 processors, 16 host CPUs, 1 run of 1; the
licensed disk is local; the console is kept in the evidence store, directory
``ia64-multimodule-lane-20261224``, under ``round6-linux``). The kernel printed ``Number of logical nodes in system = 16``,
``Number of memory chunks in system = 16``, ``32 CPUs available, 32 CPUs total``,
``Brought up 32 CPUs`` and ``Memory: 31491088k/31680768k available``, which is
the 16 x 2 GiB the machine holds, and found the IO9 card of each of the 16
modules. The console also carried 78652 ``Oops: timer tick before it's due``
lines (see Guest time), one ``sn_console.c:975`` ``WARNING`` and ``unable to
retrieve system serial number``, none of which stopped the boot. Nobody logged
in, so how the kernel uses the memory of each node, and whether the later
modules' network works, was not looked at.

Repeats on one build (a fast build, 12G and 16 host CPUs, 26 December 2026):
three of four launches reached ``login:`` and passed all ten assertions of the
acceptance check. The fourth (no ``-d unimp``) ended about 2.7 minutes in, with the console
stopped after ``Switching to RAM and testing CPU ... DONE``, which is where the
single-plane failures below stop; its cause was not logged. The three passing boots took 3486, 3813 and 4076
seconds from container start to the ``login:`` bytes, at host load averages of
168, 189 and 380 at launch; the third run had a gdb attached (one conditional breakpoint, never hit) for its first 25 minutes. The
98 minutes the first boot showed was the harness waiting out its repeat timeout
after the prompt. About 23 minutes of the first repeat were the sixteen interfaces'
DHCP waits (about 87 seconds each; the ITC advanced 294 and 302 seconds over two
301-second wall windows, so that is guest wall time and not host load). Each
interface line ends ``failed.`` rather than ``no link present``: the model's BCM570x
port reports link up with no peer behind it. The acceptance check judges the
boot and passes on the saved console.

Before the router L1s were typed ``D`` neither layout got that far (in a model
run). Every module console printed ``cache_advert: timed out locking`` (``0x21``
or ``0x2`` is the vector route to the router, not an error code), and the
PROM's die routine then stored ``0x0001000100000000`` to
``SH_CRB_MESSAGE_CONTROL`` from every node, with history words ending ``0x8d``
or ``0x8d8b`` (22 stores on the single plane). Some
runs instead stopped on the processor self-test failure tail (``0xffaf5f20``) of one processor on the dual
plane (CPU 19 and CPU 13 in two runs; the single-plane run with the same
build passed that test on every node). The chips repository
(``software/firmware/snprom/numalink-neighbours.md`` at ``37ce2d2b1daf``,
sections "Sixteen modules on one router" and "What the holder does between
the lock and its two writes") reads the cause as follows (*software
expectation*): with the default letter ``O`` the PROM reads the router L1's
board information area first, and the model's answer is rejected eleven times,
so the lock holder is slow, the other nodes' ten-second wait expires, their
mailbox traffic interleaves, replies are lost and each node dies with code
``0x8d``. That the ``D`` letter is what removed the stop is what the runs before and
after the change show (in a model run, with one change between them); that a
real 350's router reports ``D`` is *inferred*. The processor self-test failure
came and went between runs of one build, and its cause is *unknown*.

An installed RHEL 5.11 disk (kernel 2.6.18-398.el5) boots through ELILO on every
ring from two to eight modules, ``-smp`` and ``-m`` two processors and 2 GiB a
module, to its ``login:`` prompt (one boot of each size in a model
run on a fast build with the default accelerator; the consoles are kept in the
evidence store, directory ``ia64-multimodule-lane-20261224``). On each the
kernel counts every module as a logical node with its own memory chunk, brings
up every processor and finds every module's IOC4 (``IO9 card detected``) and
QLA12160:

.. list-table::
   :header-rows: 1

   * - Modules
     - ``Number of logical nodes``, ``Brought up``
     - ``Memory:`` (available/total)
   * - 2
     - 2, 4 CPUs
     - 3845152k/3926848k
   * - 3
     - 3, 6 CPUs
     - 5819888k/5909280k
   * - 4
     - 4, 8 CPUs
     - 7794608k/7891696k
   * - 5
     - 5, 10 CPUs
     - 9769312k/9874128k
   * - 6
     - 6, 12 CPUs
     - 11744016k/11856544k
   * - 7
     - 7, 14 CPUs
     - 13718752k/13838992k
   * - 8
     - 8, 16 CPUs
     - 15693440k/15821392k

Each console has the kernel line ``AP wakeup using external interrupt vector
0x12`` (in a model run). That the other nodes' processors park in the PROM until
that wake arrives over the cables is *inferred*. Rings of five to eight
modules print one ``WARNING: at drivers/serial/sn_console.c:975
sn_sal_console_write()`` with a call trace, next to the ``timer tick before it's
due`` lines described above; rings of two to four do not (in a model run, one
boot each; the cause is *unknown*). In rings 5, 7 and 8 a timer-tick line splits
the ``Welcome to Red Hat Enterprise Linux Server`` banner, so a literal match of
that banner misses it there. No login was made, so per-node
memory use at run time (``/proc/zoneinfo``), the later modules' network and a
second boot of each size were not looked at. The node consoles after the first
show only the PROM text up to ``Discovering local I/O``. The single module is unchanged:
``-smp 2`` reaches ``Shell>`` and prints ``Found 1 objects (1 chipsets, 0 routers, 0
iochipsets)`` and ``2 CPUs on 1 nodes found.`` (in a model run).

Tests
-----

``tests/qtest/sgi-altix350-test.c`` checks the image endpoints and early RAM
without executing its test data as firmware. It also covers the machine's
wiring: the SHub and PIC interrupt routes, the IOC4's serial, IDE and
time-of-day paths, the ISP12160 and BCM5701 adapters' placement and DMA, and
that firmware writes and unsupported accesses are refused and logged.
The same test covers the flash options: a ``-drive if=pflash`` file and a bound
``node0-flash`` each show a built file's variable area and firmware, a word
programmed through the bound flash reaches its file, the machine boots on the
state ``qemu-sgi-machine-init`` creates, and the refusals above hold. It also
checks that a machine reset enters the L1 first, holds the processor once and
clears the ``cr.iva`` a program set on each processor.
``tests/qtest/sgi-shub-test.c`` covers the SHub's junk-bus UART, flash,
comparator gate, stored cells and two processors on a fixture machine, and the
machine test above the rest of its registers. ``tests/qtest/ia64-cpu-test.c``
covers the processor. A CPU-target build is required
to run them.

``tests/qtest/sgi-altix350-multimodule-test.c`` holds the multi-module cases.
They start each ring size and each 16-module layout with erased flashes and no
PROM, and check from the qtest's view that the modules and routers exist, that
the cables are exactly those printed above with every end used once, that each
module's node and L1 name its bay and slab 0, and that, once node 0 has
numbered the others by vector writes along the cables, module ``k`` answers at
NASID ``2k`` with its own identity word and its own memory, and that each
router answers its chip word as part ``0x239``. A cable wired to the wrong
port reaches another module, so its identity or memory is wrong. A
three-module case with two ``-nic`` checks each riser's NIC and station
address, its PIC buses, ISP12160 buses, IDE channel, flash store and L1 serial
line, and that the third NIC has no backend. Further cases check that claims
wait for unique NASIDs, that a ring survives one down cable and is cut by two,
and that a topology, node count, ``-m``, ``-smp``, ``-bios`` or flash binding
the machine does not build is refused with its reason.

``tests/functional/ia64/test_altix350_prom.py`` boots the stock PROM to the end
of its processor test and to its EFI shell prompt. ``ALTIX350_PROM`` names
the image, which is never part of the tree. Without that variable the test is
skipped silently, so CI does not run it. Run it by hand with the variable set
before changing anything the PROM touches.

.. _altix350-open-rows:

Open rows
---------

Each row is a statement this page rates *approximation* or *unknown*, with
where its evidence stands: "cited" names a source (chips paths are from the
root of the chips repository, at ``7e7f3d68caf9``), "reached" says a recorded boot
takes the path, and a row with no source says what would settle it.
Manufacturer-only fields no supported guest reads stay deferred until one
does.

.. list-table::
   :header-rows: 1
   :widths: 28 12 60

   * - Row
     - Rating
     - Disposition
   * - Whether the Origin 350 PIC quirks apply to the Altix riser
     - *unknown*
     - No source separates the two. The boots reached only the PROM's
       crossbow reads, the interrupt round trip and DMA, which the
       qtests cover; a quirk outside those is not shown to be reached
       by a recorded boot. A PROM trace of the riser's PIC would
       settle it.
   * - EFI driver's SCSI id for the ISP12160 adapter; id 0 not tried
     - *inferred*
     - The EFI driver's initialisation sends mailbox ``0x30`` (set initiator
       ID) once per channel, with ID 0 on both: a default of its own,
       with no table, EFI variable or NVRAM read behind it
       (*software expectation* from the decompile, chips
       ``software/firmware/snprom/efi-qlogic.md`` section 4,
       ``a5d52987``). That the chip accepts 0 is *inferred* from the
       shipping PROM doing it; the ISP12160A data sheet does not say,
       and the QLA12160 guide gives a board default of 7. The ids 1
       and 3 seen in boots to the EFI shell are device targets (a
       pass-through target is channel * 16 + SCSI ID, inferred), not
       initiator IDs. The model accepts the command with ID 0 and
       refuses a disk at target 0, as a SCSI target cannot share the
       initiator's ID (qtests). The ID is fixed at realize: Linux's qla1280
       sends its own initiator ID (default 7) once it attaches, and the model
       does not follow it, so 0 stays refused and 7 stays open to a disk.
   * - Behaviour of a board with an empty flash
     - *unknown*
     - No recorded boot starts an erased flash; only a qtest does, and
       nothing runs from it. Silicon behaviour has no source.
   * - Bytes the PROM writes between 0x100000 and 0x1f0000
     - *unknown*
     - Cited: the store layout in chips
       ``software/firmware/snprom/efi-boot.md``. The stock PROM writes
       the bytes on every run to the EFI shell; one model run shows it
       and what they mean is not known.
   * - Why the first ``setenv`` record skips 0x100
     - *unknown*
     - Seen in one model run per stock PROM; no source for the skip. Only a
       ``setenv`` at the POD prompt reaches it, a boot to Linux does
       not.
   * - Whether the PROM appends correctly after two builder-made records
     - *unknown*
     - Untested and not on a boot path (builder-made stores are a tool). Test
       that settles it: boot a builder-made store, ``setenv`` twice,
       reboot.
   * - RAM answers from reset, so the SAL table at 0x1000000 works before
       memory init
     - *approximation*
     - The PROM stores and reads the table before training memory (the page's
       own account). DRAM training is not modelled, by design.
   * - Which MSR indices a Madison implements
     - *unknown*
     - In a model run the stock PROM faults on index ``0xf80001``. Chips
       ``software/firmware/snprom/pal-msrs.md`` tabulates the indices
       the PAL images use. Which others silicon implements has no
       source.
   * - Reset values of MSR 1536 and 1715
     - *unknown*
     - Reached on every boot (the PROM reads and branches on both). Chips
       ``software/firmware/snprom/pal-msrs.md`` gives 1715 bits 15:8
       as compared with a PAL_B header byte; no reset value is given.
   * - Whether the microcode behind ``br.ia`` runs the same image check with
       the same key
     - *unknown*
     - Reached on every boot. Chips
       ``software/firmware/snprom/pal-authentication.md`` describes
       the check in the PAL images; what the microcode does has no
       source.
   * - Error code the processor returns when an image check fails
     - *unknown*
     - No recorded boot reaches it: the stock image verifies. Chips
       ``software/firmware/snprom/pal-authentication.md`` gives the
       PAL routine's own failure return, not the microcode's.
   * - Whether the ``br.ia`` table load succeeds on hardware and what it
       changes
     - *approximation*, *unknown*
     - Not shown to be on a boot path; the page describes the call. A PAL
       trace of its call site would settle it.
   * - Real Itanium 2 behaviour for the reserved M word and B word
     - *unknown*
     - Cited: chips ``software/firmware/snprom/pal-instructions.md``. The
       PROM's PAL executes both; hardware behaviour has no held
       source.
   * - M word ``0x108000000``: cache-array command, or no-op
     - *approximation*
     - Cited: chips ``software/firmware/snprom/pal-instructions.md``. Reached
       by the PROM's PAL on every boot.
   * - B word ``0x48000000`` as a return from interruption
     - *approximation*
     - Cited: chips ``software/firmware/snprom/pal-instructions.md`` (12
       PAL_B sites). The stock boot to the EFI shell reaches none of
       the 12 sites, so the rule rests on the page's tests.
   * - Both words run with no fault on family 0x1f, PL0, qp 0
     - *approximation*
     - In a model run on a throwaway build: 86 sites per CPU under the stock
       PROM. The M word is reached, the B word is not.
   * - Other reserved-word sites follow the same rule
     - *approximation*
     - Cited: chips ``software/firmware/snprom/pal-instructions.md`` (one
       site, ``0xfffca400``); the same 86-site run. Reached.
   * - Hardware effect of the M word no-op reading
     - *unknown*
     - Cited: chips ``software/firmware/snprom/pal-instructions.md`` grades
       the reading *inferred*. Reached on every boot.
   * - Third reserved word ``0x21b0000000`` runs as a no-op
     - *approximation*
     - Cited by the page: SDM volume 3, Table 4-45 (not re-read in this
       pass). Reached; the first site is ``0x21b1c00000``. The model
       has no cache line state to write back, which bounds the
       approximation.
   * - Hardware effect of the third reserved word
     - *unknown*
     - Cited by the page: SDM volume 3, Table 4-45 (not re-read in this
       pass), and the PAL images. A cache-line operation whose effect
       the model does not carry.
   * - MSR 1212 bit 14 set after a ``0x9021`` command
     - *approximation*
     - Reached: three PAL images issue the command and poll msr 1212 bit 14
       (chips ``software/firmware/snprom/pal-instructions.md``, entry
       K). The poll never ends without the bit, so the model sets it;
       whether silicon clears it is unknown.
   * - MSR 1212 bits 13:0 ``0x317c`` and MSR 1226 constant on hardware
     - *unknown*
     - Reached in the same poll. The constants come from PAL 7.79, 5.73 and
       2.25 (chips ``software/firmware/snprom/pal-instructions.md``);
       the images never show silicon varying them.
   * - Three store cases treated as no change
     - *approximation*
     - Not shown to be reached by a recorded boot. ``ia64-cpu-test`` holds
       the three cases. A guest trace counting such stores would
       settle it.
   * - RSE spills logged as ALAT-removing stores
     - *approximation*
     - Cited by the page: SDM volume 1, 4.4.5.3.2, p. 1:67 (not re-read in
       this pass). Not shown to be reached by a recorded boot.
   * - Granule mask (1 GiB granules, 1024-store chunks) when the log laps
     - *approximation*
     - Cited by the page: SDM volume 1, 4.4.5.3 (not re-read in this pass).
       Needs a lapped log on a multi-CPU run; no recorded boot is one.
   * - Another vCPU's store compared at full width, not 20 bits
     - *approximation*
     - Cited by the page: Itanium 2 reference manual, Table 5-1 (not re-read
       in this pass). Not shown to be reached by a recorded boot.
   * - Whether silicon compares snooped stores on 20 bits
     - *unknown*
     - Cited by the page: Itanium 2 reference manual, local pipeline only
       (not re-read in this pass); no source held states the snoop
       width.
   * - Another vCPU's store to non-RAM changes no entry
     - *approximation*
     - No source. Not shown to be reached by a recorded boot.
   * - Store crossing a page logged with the bytes after its first byte in
       RAM
     - *approximation*
     - No source. Not shown to be reached by a recorded boot.
   * - One round-robin pointer when the ALAT is full
     - *approximation*
     - Cited by the page: Itanium 2 reference manual, 5.1.1 (not re-read in
       this pass). Not shown to be reached by a recorded boot.
   * - Whether the PAL or any guest depends on ``fc`` not reaching other
       vCPUs' ALAT
     - *unknown*
     - Cited by the page: SDM volume 3 (``fc``) and volume 1, 4.4.5.3.2 item
       3 (not re-read in this pass). No recorded two-CPU guest run
       shows a dependency; a guest that does would settle it.
   * - Cache-array port command layout
     - *approximation*
     - Cited: Ghidra disassembly of one PAL image. Reached: the PROM's
       processor test runs the cache tests; a functional test covers
       it.
   * - ``fc`` drops the data of hit lines at both levels
     - *approximation*
     - Cited by the page: SDM volume 3, p. 3:61 (not re-read in this pass).
       Reached: a SLES 9 installer kernel uses ``fc`` and its livelock
       cleared with it.
   * - ``fc.i`` leaves a modelled line in place
     - *approximation*
     - Cited by the page: SDM volume 3, p. 3:61 (not re-read in this pass).
       Not shown to be reached by a recorded boot.
   * - Private L3 ways: meaning of state 3, write-back on disable, coherence
     - *approximation*
     - Cited: chips ``software/firmware/snprom/pal-msrs.md`` (procedure 520).
       Reached: the PAL builds its early table in L3 before DRAM
       works.
   * - Page-table walker, ``fc.i``, physical invalidation and ``br.ia`` read
       the ways on hardware
     - *unknown*
     - No source. Reached by the ``br.ia`` image check, which reads through
       the model's view; the limit is stated on the page.
   * - MSR 1536 bits 59:48 (L3 ways) on hardware
     - *approximation*
     - Cited: PAL_B 5.73's ``PAL_CACHE_INFO`` at ``0xffea0430`` and chips
       ``software/firmware/snprom/pal-cache-info.md``. Reached by the
       PAL cache tests.
   * - What MSR 1559 holds on hardware (ratio field)
     - *unknown*
     - Cited: chips ``software/firmware/snprom/smp-and-timers.md``: bits
       26:22 are the multiplier M, PAL_FREQ_RATIOS returns M/2, and
       the page itself says what silicon holds is unknown. Reached
       once by the PAL CPU test.
   * - Silicon encoding of the MSR 1559 slice bits 21:19
     - *unknown*
     - Cited: chips ``software/firmware/snprom/boot-sequence.md`` (SAL_A
       takes bits 21:19 as ``r33``; zero for a single processor at
       position 0). The model boots the zero-read path.
   * - Silicon encoding of the slice bits, from the SHub 2 (Altix 4700) runs
     - *unknown*
     - No recorded boot of this machine reaches it: the SHub 2 PROM runs on
       the Altix 4700 model, and the run's evidence directory is named
       on the page.
   * - MSR 1552 bit 2 set after every write
     - *approximation*
     - No source for the bit's life. Reached: the PAL polls it after each
       command and the poll never ends without it. The bit never
       clears in the model.
   * - MSR 1730 training loops jump to the end state
     - *approximation*
     - Cited: PAL_A and PAL_B loop disassembly (thirteen copies). Reached on
       every boot.
   * - Interrupt addressed by ``cr.lid`` goes to the first CPU with that
       value
     - *unknown*
     - No source. Not shown to be reached: it needs firmware to send an
       interrupt in that window.
   * - PAL_B self-test: ITC and ``cr.itm`` written 100 ticks ahead
     - *approximation*
     - Cited: PAL_B 5.73 at ``0xffeebde0``, read from the stock image; no
       chips page holds the address. The stock PROM's self-test
       reaches it.
   * - Hardware rule for a ``cr.itm`` match the ITC has already passed
     - *unknown*
     - No source. Reached: the self-test writes a past match (row above). The
       model raises one interrupt for a match up to 100 ms behind the ITC, at
       a ``cr.itm`` write or at a ``cr.itv`` write that unmasks the timer, and
       arms nothing for an older one (:ref:`Altix 3000 page <altix3000>`);
       chips
       ``software/firmware/snprom/smp-and-timers.md`` names an
       interrupt that fires while the ITC is past ``cr.itm`` as the
       defect to avoid.
   * - FP Software Assist for unnormal operands in the listed instructions
     - *approximation*
     - Cited by the page: SDM volume 1, 5.4.1.2 (not re-read in this pass).
       Reached: the PAL FP self-test and SAL_B's ``fnorm`` before
       printing.
   * - Reset order of L1, SHub and processors on a real module
     - *unknown*
     - No source. The page covers machine reset, not boot; a boot runs from
       reset once.
   * - Whether a Linux guest reaches a login after a machine reset
     - *unknown*
     - Not shown by any recorded boot. A guest reboot on the current model
       would settle it; it would also give the SHub warm-reset row a
       path.
   * - Whether real memory survives a warm reset
     - *unknown*
     - No recorded boot reaches it, and no source gives the answer.
   * - Checkstop default action (shut down)
     - *approximation*
     - Cited by the page: chips ``software/firmware/snprom/pal-b-halts.md``
       and ``software/firmware/snprom/smp-and-timers.md`` section 4
       (machine check, INIT and rendezvous). Neither uses the word
       checkstop, and the default action is the model's. It fires only
       on a failed access; no recorded boot has one.
   * - MSR 1640 bit meanings (4, 7, 53, 56, 57), MSR 1558 and 1417, and the
       empty-slot read result
     - *unknown*
     - Cited: chips ``software/firmware/snprom/boot-sequence.md`` (the
       hand-off sets msr 1640 bit 56) and
       ``software/firmware/snprom/pal-b-halts.md`` (a stop that sets
       msr 1640 bit 63, and one that tests bit 4); the other bits have
       no source. The PROM probes empty slots at boot, but a probe is
       not shown to raise a check.
   * - ``fc`` table row (restates the two ``fc`` rows)
     - *approximation*
     - Restates the two ``fc`` rows above: SDM volume 3, p. 3:61 (not re-read
       in this pass) and the SLES 9 installer kernel's use of ``fc``.
   * - ISP12160 firmware not executed; mailbox and queue commands answered at
       register level
     - *approximation*
     - Cited: chips ``devices/isp12160/README.md`` and
       ``devices/isp12160/registers.md``; the firmware is not held.
       Reached: the EFI driver and Linux ``qla1280`` use only the
       commands answered.
   * - Status bits other than bit 13 on an empty XIO port
     - *approximation*, *unknown*
     - Cited: chips ``devices/shub_ii/README.md`` (check B3 reads ILCSR bit
       13 only, a software expectation). Reached: the PROM reads the port for I/O
       discovery.
   * - IOC4 DMA block: end-block word, byte counts after an abort,
       table-fault behaviour
     - *approximation*
     - Cited: chips ``devices/ioc4/ata.md``, which lists as unknown the
       endpoint of the 64-bit address, the timing and whether a stop
       on an idle engine writes, and the public ``sgiioc4`` driver
       (software expectation). The end-block word, the byte counts
       after an abort and table-fault behaviour are the page's own
       reading of that driver. Not shown to be used by a recorded
       boot. A PROM or driver that reads the end-block word would
       settle it.
   * - Force-with-pin on a disabled input
     - *approximation*, *unknown*
     - Cited: chips ``devices/pic/README.md`` (flush records, a software expectation;
       the force-with-pin role is inferred from accessor names only).
       The SN2 driver calls it when a dispatch ends, so a Linux boot
       reaches it; the disabled-input case is not shown.
   * - Forced PIC packet delivered 1000 ns after the force write
     - *approximation*
     - Chips ``devices/pic/README.md`` states: force latency unknown, no
       source gives a delay; a timestamped bus capture or a PIC
       specification would settle it. Reached: SN2 kernels force at
       interrupt exit and reach login.
   * - ``SH_EVENT_OCCURRED`` bit 20: edge latch, no re-latch on acknowledge
     - *approximation*, *unknown*
     - Cited: chips ``software/firmware/snprom/l1-requests.md`` (rev
       ``809eb279bb54``; event bit 20 is the UART interrupt) and Linux
       2.6.18 (RHEL tree not read). Chips
       ``devices/shub/interrupts.md`` records that no PROM code reads
       bit 20. The rule suits every kernel that reaches login.
   * - NIC station address from ``emu-id``
     - *approximation*
     - A project identity rule, not a hardware fact; no source applies. The
       NIC exists only with ``-nic``.
   * - Empty PIC slot: type 0 config read returns all ones
     - *approximation*, *unknown*
     - Cited: chips ``devices/pic/README.md`` (section "Config read to an
       empty slot": an empty slot may return ``0xffffffff`` with no
       machine check, or fail the protected read; either is "absent")
       and ``software/firmware/snprom/smp-and-timers.md``. Reached:
       the PROM probes each slot at boot. What a real empty slot
       returns is unknown.
   * - Failed processor access is a checkstop, not a machine check
     - *approximation*
     - Restates the checkstop row above: chips
       ``software/firmware/snprom/pal-b-halts.md`` and the page's own
       machine-check reading; the default action is the model's.
   * - A later node in a multi-module machine gets no pflash drive
     - *approximation*
     - Not shown to be reached by a recorded boot: boots bind stores, and the
       drive belongs to node 0.
   * - Every SHub resets to NASID 0
     - *approximation*
     - Cited: SAL 5.04 (the PROM assigns 0, 2, 4; software expectation).
       Reached: the two-module boots reach NASID 2.
   * - Two nodes on one NASID: both claims off, own overlays answer
     - *approximation*
     - No source. Reached: the collision happens before the PROM numbers
       nodes, which the two-module boots pass.
   * - Claims give reach into another node's RAM with no directory, latency
       or routing
     - *approximation*
     - No source; coherence and routing are outside the model by design. Not
       shown whether a boot uses a claim.
   * - Claim off while every cable of the node is down
     - *approximation*
     - No source. Not shown to be reached by a recorded boot.
   * - Node with no cable is a lone node and keeps its claim
     - *approximation*
     - No source. Reached: every single-module boot is such a node and
       reaches ``Shell>``.
   * - Cut-off node: stores dropped, loads refused
     - *approximation*
     - No source. Not shown to be reached by a recorded boot.
   * - SHub 2 address-mode V on a real chip; default V 0
     - *approximation*, *unknown*
     - No source. Reached only by a SHub 2 guest, which is the Altix 4700
       model's; not by a SHub 1 boot.
   * - SHub 2 address space 2 alias serves plain stores (AMO not modelled)
     - *approximation*
     - Cited: chips ``devices/shub/shub2.md`` (software expectation). Reached
       only by a SHub 2 guest, which is the Altix 4700 model's; not by
       a SHub 1 boot.
   * - Other SHub 2 address space 2 behaviour
     - *unknown*
     - No source. Reached only by a SHub 2 guest, which is the Altix 4700
       model's; not by a SHub 1 boot.
   * - Firmware behaviour with an out-of-range NASID (SHub 2)
     - *unknown*
     - Cited: chips ``devices/shub/shub2.md`` and
       ``software/firmware/snprom/l1-requests.md`` (software
       expectation). Reached only by a SHub 2 guest, which is the
       Altix 4700 model's; not by a SHub 1 boot.
   * - The SHub 2 image's own NASID limits
     - *unknown*
     - No source. Reached only by a SHub 2 guest, which is the Altix 4700
       model's; not by a SHub 1 boot.
   * - Whether the chip masks, refuses, wraps or aliases an out-of-range
       NASID
     - *unknown*
     - No source. Reached only by a SHub 2 guest, which is the Altix 4700
       model's; not by a SHub 1 boot.
   * - Model's alias of own memory at physical 0 for an out-of-range NASID
     - *approximation*
     - The model's rule; no source. Reached only by a SHub 2 guest, which is
       the Altix 4700 model's; not by a SHub 1 boot.
   * - SHub DMA view stays on for an out-of-range NASID
     - *approximation*
     - The model's rule; no source. Reached only by a SHub 2 guest, which is
       the Altix 4700 model's; not by a SHub 1 boot.
   * - SHub 2 second processor ``sapic-id`` ``0x0080``
     - *approximation*
     - Cited: chips ``devices/shub/shub2.md`` (software expectation). In one
       model run of the SHub 2 PROM on the Altix 4700 model
       (``altix-4700-election-proof-2026-11-26``, a throwaway tree):
       CPU 1 read back ``cr.lid`` ``0x800000``, the id ``0x0080``.
       That run stopped at an unsupported read, not at a login.
   * - SHub 2 processor keeps writes to ``cr.lid`` bits 31:16
     - *approximation*
     - In the same model run of the SHub 2 PROM
       (``altix-4700-election-proof-2026-11-26``): CPU 1 kept
       ``cr.lid`` ``0x800000`` across the write at ``0xff674b80``. A
       single run in a throwaway tree; no source says what silicon
       keeps.
   * - SHub 2 reset window: short image placement and erased tail
     - *approximation*
     - Cited for address and size (software expectation; chips
       ``devices/shub/shub2.md``). The same SHub 2 PROM run
       (``altix-4700-election-proof-2026-11-26``) executed from the
       reset window, so a SHub 2 guest reaches it; the erased tail and
       the layout are the model's.
   * - SHub 2 reset window read-only; write refused and logged
     - *approximation*
     - The model's rule; no source. Reached only by a SHub 2 guest, which is
       the Altix 4700 model's; not by a SHub 1 boot.
   * - SHub 2 flash: 16 MiB, top 12 MiB at the reset window
     - *software expectation*
     - Read from the SHub 2 PROM's flash routines (chips
       ``devices/shub/shub2.md``). Reached only by a SHub 2 guest, which is
       the Altix 4700 model's; not by a SHub 1 boot.
   * - SHub 2 cable tests prove claims through cables the node holds
     - *approximation*
     - Test fixture only; not a guest path.
   * - NASID beyond V's bits turns off claim and cacheable alias
     - *approximation*
     - The model's rule; no source. Reached only by a SHub 2 guest, which is
       the Altix 4700 model's; not by a SHub 1 boot.
   * - Node 0 or later modules' flash from a pflash drive (qtest)
     - *approximation*
     - Test route only; boots bind stores.
   * - Module n is rack 1, bay n in its L1 and ``SH_SCRATCH2``
     - *approximation*
     - A model choice. Chips ``software/firmware/snprom/l1-requests.md``
       (request 3) shows the PROM takes the rack from ten bits of the
       module word and requires a bay below 256, so rack 1 and bay n
       are within what it takes. Reached: the two-module boots run
       with these identities.
   * - Whether the PROM's crawl discovers the ring wirings
     - *unknown*
     - In two-module model runs node 0 reaches ``Shell>`` and node 1
       stops earlier. Chips
       ``software/firmware/snprom/numalink-neighbours.md`` at ``f849116e89fa``
       describes the crawl. Node 1 finishing would settle it.
   * - Stand-in L1 answers for each router
     - *approximation*
     - The router's L1 answers requests ``0x0003``, ``0x0013`` and ``0x000e``
       as a brick of type letter ``D`` with no processor. The three requests
       and the reply format are a *software expectation* from the PROM image
       (chips ``software/firmware/snprom/numalink-neighbours.md`` at
       ``37ce2d2b1daf``, "What the holder does between the lock and its two
       writes"). That a 350's router reports ``D`` is *inferred*, and no
       listing or capture of a real router's reply is held. Letter ``O``,
       the default, makes the PROM read a board information area first, which
       this L1 does not serve. Slot 0 and slab 0 in the replies are *inferred*.
   * - Router pins make it an ordinary router
     - *approximation*
     - No source. A router answers the PROM's discovery, lock and mailbox
       requests in the 16-module runs above; whether it routes as hardware
       does is not shown.
   * - Dual-plane cycles: how the crawl and loop detector treat them
     - *unknown*
     - No source. The dual plane's PROM discovery completes in the runs above
       (18 objects found); how the loop detector treats the cycles is not
       shown.
   * - 2 GiB of RAM per module
     - *approximation*
     - The model's choice. The two-module ring boots run at 2 GiB each.
   * - Cause of the non-fatal EEPROM-read failure messages
     - *unknown*
     - Seen in three kept model-run consoles. Chips
       ``software/firmware/snprom/node-bringup.md`` at ``42a1d16c`` shows the PROM's
       only EEPROM path is the L1 request ``0x0006`` (DIMM identity,
       16 slot pairs); the cause of the failure on the second module
       is not given. The messages do not stop the boot.
   * - What a non-boot-master processor prints; SHub 2 and 8+ module
       behaviour
     - *unknown*
     - Cited: chips ``software/firmware/snprom/smp-and-timers.md`` at
       ``676e4e3fa073`` (software expectation). In a model run node 1 stops after local I/O discovery
       in the two-module boots.
   * - Whether the PROM found the printed cables
     - *unknown*
     - ``Found 2 objects`` prints in a model run. Chips
       ``software/firmware/snprom/numalink-object-count.md`` at ``62f57626aa31``
       explains the count; whether it matches the cables built is not shown.

.. _altix350-io10:

IO10 base I/O card: unsupported
-------------------------------

The machine models the IO9 base I/O card only. The IO10, the standard card on
the later Altix 350, carries an IOC4 and a Vitesse VSC 7174 SATA controller
(*software expectation*: Linux's variant test names that pair) and
drives its disks over SATA; its Ethernet controller is unknown (chips
``platforms/sn2/io10-board.md``, ``7e7f3d68caf9``). There is no VSC 7174 model.
No supported guest needs it: every recorded Linux boot here uses the IO9's
ISP12160 and its SCSI disk. This is a missing device, not an approximation, so
no row rates it. A guest that must boot from an IO10 needs a VSC 7174 model and
a source for the card's Ethernet part first.
