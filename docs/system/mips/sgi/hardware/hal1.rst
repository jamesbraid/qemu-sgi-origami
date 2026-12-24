.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-hal1:

===============================
HAL1: audio gate array
===============================

Used in :ref:`sgi-ip20`, behind the DSP on the R4000 Indigo system board, and
in :ref:`sgi-ip12`, on the R3000 Indigo's CPU board.

.. seealso::

   Platform pages: :ref:`sgi-ip20`, :ref:`sgi-ip12`. Related parts: :doc:`hpc1`,
   which holds the DSP and its memory.

.. note::

   The reverse-engineering notes this page follows are at chips
   ``b39b7aae``, ``d8ac1059``, ``5d33f908`` and ``3a43be34``, and, for the
   R3000 board, ``427ee50cccad``
   (``platforms/ip12/audio.md`` and ``devices/hal1/README.md``). No
   specification or datasheet of the part is held and nothing was measured on a
   board, so the page holds no *established* fact about the part beyond what
   the R3000 board's published schematic (:src:`032-8044-003`) draws. QEMU models the part only as far as the
   DSP's program uses it, and only when the DSP core is switched on
   (:ref:`sgi-hal1-model`).

HAL1 is the name the Indigo's :term:`PROM` gives the audio gate array: the
identifier of its audio node in the configuration tree, which the IRIX
``hinv`` prints as "Iris Audio Processor" (*software expectation*,
:src:`ip20-prom-4.0.5` address ``0xbfc43c10``). The array holds the analogue
converters' controls, a digital-audio receiver and transmitter and a sample
clock selector. What the converters and the digital transceiver are is
*unknown*: no held software names a part.

.. _sgi-hal1-sources:

Sources
=======

The page uses the notes' facts that rest on a shipped binary, the stock PROM
:src:`ip20-prom-4.0.5` and the Diagnostics 5.2 image
:src:`ip20-diagnostics-5.2`, each a *software expectation* here, and, for
what IRIX waits for after it loads the DSP, the shipped IRIX 5.3, 6.2 and 6.5
audio driver objects, which have no registry entry (*software expectation*,
per chips ``platforms/ip20/audio.md``). The IRIX microcode that runs under a
booted system, ``hdsp.lod``, is a fourth DSP program that drives the array;
its stores and polls are read from the shipped file in the notes (chips
``platforms/ip20/audio-microcode.md`` at ``cfd636fa``, *software
expectation*, one reader and one decoder). The DSP's data ROMs, its
priority register and its differences from the core the model uses are in
chips ``platforms/ip20/audio-dsp56001.md`` at the same revision. The notes
also record facts from
published source for the registers neither program touches and the receive
path; this page leaves those out, and what they would settle is *unknown*. The
DSP program is decoded against Motorola's DSP56001 user's manual in the notes.

.. _sgi-hal1-identity:

Identity and placement
======================

The array has no address on the processor's or the GIO bus. The DSP reaches
it through the 15 general-purpose pins of its port B, and the processor only
loads a DSP program, starts the DSP and reads what the program leaves in the
DSP memory (*software expectation*, the notes' decoding of the PROM's DSP
program table at :src:`ip20-prom-4.0.5` address ``0xbfc43360``, and
:doc:`hpc1`). A port B word carries the data byte in bits 7 to 0 and the
register index in bits 12 to 8: the schematic of the R3000 board draws five
address lines, bit 13 as the read strobe and bit 14 as the write strobe
(*established*, :src:`032-8044-003`), and the DSP's port B has no bit 15
(*established*, :src:`motorola-dsp56000-dsp56001-users-manual-1990`). The
R4000 board's wiring is not held, so the model gives it the same five lines
(*approximation*). The DSP's programs
drive only bits 11 to 8, so register indices 16 to 31 are never used, and
whether the gate array decodes the fifth line is *unknown*. A read takes bit 13
low. A write stores the word three times with bit 14 set, clear and set again
(*software expectation*, same table).

.. _sgi-hal1-registers:

Register map
============

The PROM's DSP program, which plays the power-on chime and reports the
revision, stores one byte to each of five registers and reads one. The meaning
of each byte is *unknown* here:

.. list-table::
   :header-rows: 1

   * - Index
     - Access
     - Byte
     - Rating
   * - 6, 2, 9, 10, 12
     - one store each, in that order
     - ``0x00``, ``0x01``, ``0x00``, ``0x8d``, ``0x00``
     - *software expectation*
   * - 5
     - one read
     - the revision; the program publishes it in word 1 of the DSP memory
     - *software expectation*

The PROM treats a value with bit 7 set as no audio and prints the low byte as
the revision (*software expectation*, :src:`ip20-prom-4.0.5` address
``0xbfc01f5c``). Every published hinv of an R4000 or R4400 Indigo that lists
audio shows revision 10 (*observed*, chips ``cfd636fa``), and one of an R3000
Indigo shows 3 (*observed*, :src:`usenet-376577a2`). The notes counted about
100 post snippets per board family, reposts possible: 38 of the R3000 Indigo
snippets print 3 and 25 print 10, and every R4000 Indigo snippet that shows
audio prints 10 (*observed*, chips ``427ee50cccad``; the counts are snippets,
not machines). The
R3000 Indigo's PROM loads the same DSP program, byte for byte, and neither
board's IRIX driver reads the revision from the hardware, so software cannot
tell 3 from 10 (*software expectation*, :ref:`sgi-ip12-audio`). The service
parts lists name two gate arrays for the R3000 board, HAL1 on its first
assembly only and AUD1 on every later one, and revision 3 is *inferred* to be
HAL1 and 10 AUD1; no capture records the board revision, so which board
revision gives 3 or 10 is *unknown*. The revision is a constant of the part,
since the gate array of the R3000 board is a part programmed once
(*inferred*). The meaning of the bytes above is
*unknown* here.

.. _sgi-hal1-microcode-registers:

What the IRIX microcode does with the array
-------------------------------------------

At start-up the microcode stores register 6 as 0, register 2 as 6, register 9
as 0, register 10 as 0, register 12 as 0, register 0 as ``0x32`` and
register 1 as ``0x30``, and reads register 5. After it sets up the SSI it
stores register 2 as 7, register 9 as 1, register 10 as 1 and register 8 as
``0x1f``, then polls register 8 until bit 2 reads 0, stores nonaudio bytes
through registers 12 and 11, polls until bit 3 reads 0, and acknowledges with
``0x18`` (*software expectation*, :ref:`sgi-hal1-sources`). Register 10 is
``0x01`` there where the PROM stores ``0x8d``; the microcode never sets bit 7.
The model gives these registers the following meaning, which is all the
microcode's start-up needs:

.. list-table::
   :header-rows: 1

   * - Index
     - Model
     - Rating
   * - 8, read
     - the interrupt status, one source to a bit: bit 0 receive block, 1
       receive non-audio, 2 transmit block, 3 transmit non-audio, 4 soft. A
       source with an event reads 0 and an idle one 1, so the register reads
       ``0x1f`` after reset
     - the read sense is *inferred*: the microcode and the public audio
       diagnostic both treat a clear bit as the event
   * - 8, write
     - a one returns that source to idle; a zero changes only bit 4, which
       it forces to an event (the microcode writes bit 4 as a one in every
       acknowledge, which only makes sense if a zero there does something)
     - *inferred*, from the same two readers
   * - 10, write
     - bit 0 starts the transmitter at the time of the store and clears it
       stops it. Bits 6 to 1 give the frame rate: bits 3 and 2 the source
       (0 the 48 kHz crystal, 1 the 44.1 kHz crystal, 2 video, 3 the AES
       receiver), bit 1 a factor of 2/3 and bits 6 to 4 a divisor of one more
       than their value, applied after the 2/3. The frame rate is the
       source's rate times 2/3 if bit 1 is set, divided by that divisor:
       ``0x01`` 48,000 Hz, ``0x03`` 32,000, ``0x05`` 44,100, ``0x07`` 29,400,
       ``0x11`` 24,000, ``0x15`` 22,050, ``0x13`` and ``0x21`` 16,000. The SSI's
       word clock is twice the frame rate, left word first; the bit clock's
       multiple is *unknown*. The video and AES sources give 48 kHz and a log
       line: no video rate is known, and a receiver follows its input, which a
       board without one lacks. The PROM's chime uses the AES source
       (``tx_ctl`` ``0x8d``: source 3 with bit 7, which is *unknown*; the
       44.1 kHz crystal would be ``0x05``). The chime's tune data is written
       for 48 kHz: its increments are the note frequency times 256 over
       48,000, which gives C4, E4, G4 and C5 to within 0.00004 cent of equal
       temperament (*software expectation*); at 44.1 kHz every note would be
       about 147 cents flat. The model therefore runs the AES source at
       48 kHz (*approximation*; what a board without a digital input delivers
       is *unknown*). QEMU's wav backend resamples the model's 48 kHz voice and
       writes a 44,100 Hz header, so a spectrum of the file must read the rate
       from that header: read as 48 kHz it shows the notes at 285, 359, 427
       and 570 Hz, which is a misreading. A rate change moves the SSI's word
       clock and the audio output's rate on the spot. While the transmitter
       runs, each
       192-frame block (4 ms at 48 kHz) sets the transmit block and transmit
       non-audio events together. The transmitter's block length and the
       events' timing are *unknown*
     - the rate fields and the go bit are *software expectation*, and the
       field layout agrees with the shipped header (the table's values are the
       reviewed notes'); the video and AES rates and the event timing are an
       *approximation*, the latter to let the microcode's start-up poll
       finish. That a 6.5 driver writes ``0x05`` for a 44.1 kHz stream is the
       notes' reading of the header and is not verified here: only the 5.3
       and 6.2 drivers have run on the model
   * - 7, write
     - the enable, one bit per source, active low: the array's interrupt
       output (the DSP's IRQB) is high while a source with an event has its
       enable bit clear, for all five sources including the soft source
       (bit 4, forced by a status write with bit 4 clear). Every value is
       accepted: the microcode stores ``0x0f``, ``0x02`` and ``0x00`` (the
       last in its receive-block handler), and none sets bit 4
     - the sense, active low, is *inferred*; the stores are *software
       expectation*, per chips ``platforms/ip20/audio-microcode.md`` at
       ``cfd636fa``. The soft source reaching IRQB with enable bit 4 clear is
       a *software expectation* (the audio diagnostic alone; :re:`chips
       devices/hal1/README.md#interrupts @a0754035dc21; software
       expectation; software`)
   * - 0, 1, 2, 6, 9, 11, 12, write
     - stored and shown in the ``hal1-regN`` properties, with no effect
     - effects *unknown*
   * - 3, read
     - zero, logged once; there is no receive path
     - *approximation*

No event is ever set for the receive sources. A machine reset and a hold of
the DSP set every source idle and mask them all.

The microcode's two start-up polls (transmit block, then transmit non-audio)
have no timeout, and a clear of register 8 erases an event latched before it.
The transmit events are periodic, not one-shot, so a clear that comes after
the first event only delays the poll to the next block, 4 ms later
(*approximation*, as above; the notes say a periodic event satisfies the
polls whenever the clear falls).

.. _sgi-hal1-dsp:

The DSP and what it reaches
===========================

The DSP is a Motorola DSP56001 with its program and data in the HPC1's DSP
memory (*software expectation*: the PROM loads a program of that family into
the memory and starts it, :doc:`hpc1`). The model runs it on the DSP56300
interpreter in ``hw/coproc/dsp56300``, which shares the 56001's instruction
encodings (*inferred*: the notes decode the PROM's program table with a
DSP56300-family decoder, which rejects 13 words, all data tables). The
interpreter's cycle counts are best-case and the model adds no wait states, at
a clock of 20 MHz (*approximation*: no document held gives the DSP's clock,
and the only basis is a third-party emulator).

The program starts at P address ``0xe000``, which is word ``0x2000`` of the
DSP memory, where the PROM stores the first word of its program table
(*software expectation*, :src:`ip20-prom-4.0.5` address ``0xbfc01f5c``).
That ``0xe000`` is the reset vector of the 56001's operating mode 2 is
*inferred* from the same store and the notes' reading of the manual.

.. list-table::
   :header-rows: 1

   * - Space and range
     - Model
     - Rating
   * - P ``0x0000``-``0x01ff``
     - 512 words of on-chip program RAM, zero at reset
     - *inferred*: the PROM's program copies its inner player to ``0x40``
       and runs it there
   * - X and Y ``0x0000``-``0x00ff``
     - 256 words of on-chip RAM in each space, zero at reset
     - *inferred*, as above
   * - X and Y ``0x0100``-``0x01ff``
     - the on-chip data ROMs while operating mode register bit 2 (DE) is set;
       with it clear the range is external space, which the model leaves
       unmapped. Each release from the HPC1's reset bit restores the operating
       mode register to 2 (mode 2, DE clear), so the ROMs are hidden again
       for the next program
     - DE gating and its reset value are *established* (:src:`motorola-dsp56000-dsp56001-users-manual-1990 6.4.3.2 and
       8.3`, per chips ``platforms/ip20/audio-dsp56001.md``);
       the host resetting the DSP before every program load is *software
       expectation*;
       that the PROM stores 6 to the register before it uses ``y:$100`` to
       ``y:$1ff`` as a sine table is *software expectation*
   * - P and X ``0x8000``-``0xffff`` (X to ``0xffbf``)
     - DSP memory word ``(a xor 0x4000) and 0x7fff``
     - the points ``p:$e000`` (word ``0x2000``) and the table pairs at
       words ``0x218c`` and ``0x618c`` are *software expectation*
       (:src:`ip20-prom-4.0.5` address ``0xbfc01f5c``); the rule over the
       whole range is *inferred*
   * - Y ``0x8000``-``0xffbf``
     - DSP memory word ``a - 0x8000``
     - ``y:$8000`` is word 0 (*software expectation*, as above); the rule is
       *inferred*
   * - X ``0xffc0``-``0xffff``
     - the on-chip peripherals below
     - *inferred*
   * - Y ``0xffc0``-``0xffff``
     - off-chip: the top 64 Y locations are not on-chip peripherals (the
       56001 user's manual, 3.2.2). They are the HPC1's peripheral bus: only
       ``0xfffc`` and ``0xfffd``, the headphone converters, hold what is stored
     - that the range is off-chip is *established* (:src:`motorola-dsp56000-dsp56001-users-manual-1990 3.2.2`, per chips
       ``platforms/ip20/audio-dsp56001.md`` at ``cfd636fa``); the converters
       are *inferred* (the PROM's program ramps both and the HPC1 page reads
       the same two as the converters); the rest of the range is an
       *approximation*
   * - anything else
     - reads zero, writes are dropped, both logged
     - *approximation*

The data ROMs' contents are published in the 56001 data sheet (Motorola
DSP56001/D, Appendices C and D) as listings, not as formulas. Without a file
the model generates them from closed forms that reproduce every legible entry
of those listings (*approximation*: the contents are not read from a part, and
*inferred* that the forms agree at the few entries the listings' scan garbles;
chips ``platforms/ip20/audio-dsp56001.md``). A file can supply both
(:ref:`sgi-hal1-model`).

- Y ``0x0100``-``0x01ff``: one four-quadrant sine cycle from phase 0. Word *n*
  is ``round(2^23 * sin(2 * pi * n / 256))`` as 24-bit two's complement, with
  the single +1.0 at ``n = 0x40`` clamped to ``0x7fffff``. The table is
  odd-symmetric except at ``0x40`` and ``0xc0``, where the words are
  ``0x7fffff`` and ``0x800000``; word 1 is ``0x03242b`` and word ``0x20`` is
  ``0x5a827a``.
- X ``0x0100``-``0x017f``: the positive G.711 mu-law expansion of the code byte
  ``~n & 0x7f``, as a 16-bit magnitude shifted left 8. Word 0 is ``0x7d7c00``
  and word ``0x7f`` is zero.
- X ``0x0180``-``0x01ff``: the G.711 A-law expansion of the code byte
  ``0x80 + k`` (word ``0x180 + k``) exclusive-or ``0x55``, shifted left 8, with
  the segment ``(x >> 4) & 7``. Code ``0x80`` gives ``0x158000``, ``0xd5``
  gives ``0x000800`` and ``0xff`` gives ``0x035000``.

The PROM's tune player runs four oscillators over the Y ROM
(*software expectation*, the notes' reading of the program table; the tune
player itself is not decoded there). The IRIX microcode never writes the
operating mode register and reads neither ROM, so a ROM read during an IRIX
boot is the PROM's tune program, which runs first. The ``sgi_hal1_rom_read``
trace event gives the program counter of the first ROM read of each space from
each instruction.

On-chip peripherals
-------------------

The PROM's program stores to the bus control register at ``x:$fffe``, port
B's control, direction and data registers at ``x:$ffe0``, ``x:$ffe2`` and
``x:$ffe4``, port C's control register at ``x:$ffe1``, and the SSI's control
registers A and B at ``x:$ffec`` and ``x:$ffed``, and it polls the SSI's
status register at ``x:$ffee`` and stores to its data register at ``x:$ffef``
(*software expectation*, :src:`ip20-prom-4.0.5` address ``0xbfc43360``). The
register names and layout are the notes' reading of the 56001 manual
(*inferred*). The model keeps those registers, and also port C's direction
and data registers (*approximation*: nothing held shows them used). Other
peripheral addresses and the host port are not modelled: an access is logged
once and reads zero (*approximation*). Stores to the serial interface's
registers, ``x:$fff0`` to ``x:$fff7``, are taken and ignored without a log
line: the microcode stores its control and clock registers once, to enable
the interface's timer, and nothing depends on the timer (*software
expectation*, chips ``platforms/ip20/audio-microcode.md`` at ``cfd636fa``;
reads of those registers are still logged).

.. _sgi-hal1-interrupts:

Interrupts
----------

The interrupt priority register at ``x:$ffff`` gives each source a two-bit
priority field, not a level: 00 disables the source and 01, 10 and 11 are the
levels 0, 1 and 2. IRQA is bits 1 and 0, IRQB bits 4 and 3, the host port
bits 11 and 10, the SSI bits 13 and 12 and the serial interface bits 15 and
14. Bits 2 and 5 are IRQA's and IRQB's trigger mode, 0 level and 1 negative
edge (*established*: :src:`motorola-dsp56000-dsp56001-users-manual-1990 8.2.2.1, figure 8-5 and
tables 8-4 and 8-5`, per chips ``platforms/ip20/audio-dsp56001.md`` at ``cfd636fa``).
The model gives a request to the core at the level its field names and drops
it when the field is 00; it does not model edge triggering, so it logs once
that a register value selects it and treats the pin as level (*approximation*:
no shipped program sets it). The register is zero at reset. A source
interrupts the core only when its level is at least the interrupt mask in the
DSP's status register, which is the core's rule. The values the microcode
stores, ``0xb009`` (the serial interface at level 1, the SSI at level 2, the
host port disabled, IRQA and IRQB level-triggered at level 0) and ``0x3000``
around every array access (only the SSI, at level 2), are *software
expectation* from the same notes. The model has no host port, so that field
has no effect.

All the sources are level-sensitive requests at the vectors of the 56001's
table (*software expectation*, chips ``platforms/ip20/audio-microcode.md``
at ``cfd636fa``): ``0x08`` IRQA, which is the HPC1's request (any enabled bit
of the DSP's status register, :ref:`sgi-hpc1-dsp-side`), ``0x0a`` IRQB, which
is the array's interrupt output (:ref:`sgi-hal1-microcode-registers`),
``0x0c`` and ``0x0e`` the SSI receive and its exception, ``0x10`` and
``0x12`` the transmit and its exception. A receive request is the ready flag
with receive enabled and the interrupt enable bit 15 of control register B; an
overrun takes the exception vector instead, but does not interrupt by itself
(*established*, :src:`motorola-dsp56000-dsp56001-users-manual-1990 11.3.2.3.6
and 11.3.6`). A data read that follows a status read showing the overrun clears
it (*established*, same source). A transmit request is the empty
flag with transmit enabled and bit 14; an underrun takes the exception
vector. Reading the data register or writing it clears the flag as the status
register says. A request is raised to the core when its field is not zero
and dropped as soon as its condition goes (*approximation* for the SSI's
vectors: the notes give no condition and the model takes the 56001
manual's). The serial interface's timer vector ``0x1c`` is never raised, and neither are
the host port's vectors ``0x20`` to ``0x3c`` or the illegal-instruction vector
``0x3e``. The timer is the microcode's only use of the interface: it keeps a
48-bit tick counter that three places read (one is command 2's handler, which
neither shipped driver sends), and its re-arm and cancel routines have no
caller, so nothing the host or the array sees depends on it
(*software expectation*, the notes' whole-program read; "nothing else uses it"
is *inferred*). If it were modelled it would raise ``0x1c`` every 64 x (CD + 1)
crystal periods while bit 13 of the interface's control register is set, held
off while the priority register's SCI field is 00; the model does not.

The core is a DSP56300 interpreter: it takes the vectors above as that
family's long and fast interrupts, with the level and mask rules of the
family manual. How its compatibility mode, stack depth and vector map differ
from the 56001's is the notes' table, and nothing here depends on the
differences (*inferred*).

Port B is the gate array's bus (:ref:`sgi-hal1-identity`). The model treats a
pin as driven by the DSP where the direction register says output. It latches
the data byte into the register named by bits 12 to 8 when bit 14 rises
(*approximation*: which level or edge latches the byte is *unknown*; the
PROM's first store of the triple therefore latches register 6 twice, with the
same byte). A store that takes bit 13 low selects the register a following
read returns, with the byte on the input pins and the output pins reading
what was stored (*approximation*). The model keeps the byte of registers 0 to 15
that is stored to and gives no register any effect. Register 5 reads the
board's revision, with bit 7 clear: 10 on the R4000 board and by default on the
``sgi-hal1`` device, and 3 or 10 on the R3000 board (*approximation*: the
value is the model's choice; the hinv captures above show 10 on every R4000
Indigo and 3 or 10 on R3000 Indigos). Every other register reads zero and the
read is logged (*approximation*: the PROM's program reads register 5 only). An
index of 16 or more, which no program drives, is not decoded on either board: a store is
dropped and a read returns zero, each logged once (*approximation*: whether
the gate array decodes the fifth address line is *unknown*).

The SSI is the sample path. The PROM's program stores ``0x6000`` to control
register A, ``0x3100`` to control register B and ``0x01f8`` to port C's
control register, and polls bit 6 of the status register before each store to
the data register (*software expectation*, :src:`ip20-prom-4.0.5` address
``0xbfc43360``). The notes decode these as 24-bit words, transmit and receive
enabled and the six SSI pins selected, with the bit clock from outside the DSP
(*inferred*: the 56001 manual's layout; that the clock comes from the gate
array is *inferred* from the pins). The model sends a word on each word
clock while transmit is enabled and the pins are selected: the data register's
word if the program wrote one since the last clock, otherwise zero with the
underrun flag set. A write to the data register clears the transmit-ready
flag, the word clock sets it again, and with receive enabled each clock puts
a zero word in the receive register and sets the receive-ready flag
(*approximation*: no input source). The clock is two words to a
frame at the frame rate register 10 selects, 48 kHz until it is written,
from the first clock after transmit is enabled, and the first word after it
is the left channel (*approximation*: the frame boundary and the channel order
are *unknown*; the PROM's setup stores the byte ``0x8d`` to register 10, which
selects the AES source and so 48 kHz here).

Audio output
------------

The model sends each frame's two words, as their top 16 bits, to the audio
back end the machine is given, as signed 16-bit stereo at the frame rate
(48 kHz until register 10 says otherwise; *approximation*: the converters'
resolution, alignment and gain law are *unknown*). The headphone converters' stored values do not change the sound.
A queue of 4096 frames holds those the back end has not taken, and frames
beyond it are dropped and counted (*approximation*).

.. _sgi-hal1-model:

The model switch
================

On the ``indigo`` machine with ``-cpu R4000`` the model is off by default and
the HPC1 answers for the DSP as its own page says (:ref:`sgi-hpc1-dsp`). The
``sgi-hal1`` device that machine creates has a boolean ``dsp-core`` property,
default off, that switches it on, and takes the audio back end from its
``audiodev`` property::

   -audiodev wav,id=snd,path=chime.wav \
   -global sgi-hal1.dsp-core=on \
   -global sgi-hal1.audiodev=snd

With it on, the HPC1 no longer answers the PROM's probe or IRIX's loader. The
DSP is released when a store takes bit 0 of the HPC1's miscellaneous control
register from set to clear, and held again when one sets it (:ref:`sgi-hpc1-dsp`).
At the release the model runs the DSP for the first 50 microseconds of its
time before the store completes, which is how long the PROM waits before it
reads the answer (*software expectation*, :src:`ip20-prom-4.0.5` address
``0xbfc01f5c``; running ahead of the processor is an *approximation*). After
that the DSP runs on the virtual clock, skipping the time it spends polling for
a word clock or a block event.

The ``indigo`` machine with ``-cpu R3000A`` creates the same device with the core always on, as
that board has no stand-in: the PROM's probe is answered by the PROM's own DSP
program. The ``audio-revision`` property of the device is the gate array's
revision byte, 3 (HAL1) or 10 (AUD1), and anything else is refused; its default
is 10, and the R3000 machine sets it to 3 unless the machine setting ``aud1``
is on (:ref:`sgi-ip12-audio`, *approximation*). The audio back end is the same
``audiodev`` property. The DSP's reset, wake and interrupt lines reach the
audio block as on the R4000 board; the interrupt line goes to INT2 local 1
bit 4 (*software expectation*, :ref:`sgi-ip12-audio`).

An optional ``data-rom-file`` property names a file of 512 little-endian
32-bit words, the 256 words of the X ROM and then the 256 of the Y ROM, each
masked to 24 bits, and an invalid file fails the machine's start. It
overrides the generated tables above.

The DSP's program is whatever the guest stores into the memory. The DSP's
view of the HPC1's registers, its DMA and its handshake are in
:ref:`sgi-hpc1-dsp-side`. The audio block routes the DSP's accesses to
``y:$ffe0`` to ``y:$ffed`` there, and reads the counter at ``y:$ffe5`` from
virtual time itself.

With the switch on, an IRIX boot needs no stand-in reply: the microcode's own
first store of ``0xffff`` to the handshake word ends the driver's wait. On
the model, IRIX 5.3 and 6.2 on the ``indigo`` machine boot to the login
prompt with the audio controller in ``hinv``, the loader runs the shipped
microcode, and ``sfplay`` of a 44.1 kHz stereo AIFF exits normally and writes
the file's samples to the audio output unchanged, at the 44.1 kHz rate the
microcode selects (*model behaviour*: that is what the model does with that
software, not a hardware measurement). The player's parameter sets, which wait for a reply on the reply ring
(*software expectation*, chips ``platforms/ip20/audio-rings.md`` at
``cfd636fa``), return, so the microcode's reply path works; the ring protocol
was checked no further. Whether other applications or other commands work is
*unknown*.

Model limits
============

- With the switch off, on the R4000 board, the model has no HAL1. The revision
  the PROM reads comes from the HPC1's DSP memory, where the model writes 10
  when the DSP is released (:ref:`sgi-hpc1-dsp`, *approximation*), and the
  machine makes no sound. The R3000 board has no such switch.
- With the switch on the model has a DSP, port B, the SSI and an audio output,
  and of the array the revision, the interrupt status and its interrupt
  output, and the transmitter's start and rate
  (:ref:`sgi-hal1-microcode-registers`). The receive path, the converters' gains and the digital interface are *unknown*
  and not modelled.
- The tune the stock PROM plays is the PROM's own program running on the core,
  not a recording. The Y ROM it reads is the generated sine, or whatever table
  the ``data-rom-file`` supplies.
- Whether the microcode's other uses of the array work is *unknown*: the model
  has been run against the microcode only as far as its start-up poll.

Tests
=====

``tests/qtest/sgi-hpc1-dsp-test.c`` checks the revision byte the model
leaves in the DSP memory with the switch off (:doc:`hpc1`).
``tests/qtest/sgi-hal1-test.c`` stores a short DSP56001 program in
the DSP memory with the switch on. It checks that the probe's answer is there
50 microseconds after the release, the memory fold at the corner cases above,
the data ROM from a file, and the generated ROM tables' reference values
and symmetry without one, that a release hides the ROMs again, port B's write
strobe and the revision read, the microcode's start-up stores, the status
read and its acknowledge, and the block event that ends the poll even when
the clear of the status comes after the first event, IRQA from the HPC1 and IRQB from HAL1 and
the SSI's transmit interrupts, with the priority register's field coding and the status mask's gate, the serial interface's stores taken without a log line, the SSI's
frames in the wav file a back end writes and their rate over virtual time, that a hold stops them, a migration,
that the switch off leaves the controller's own reply and that the switch on
leaves none. On the ``indigo`` machine with ``-cpu R3000A`` it runs the probe against a
short DSP program for revision 3, 10 with ``aud1=on`` and 3 with
``aud1=off``, the SSI's frames reaching the audio back end, the handshake word
reaching INT2, a release that gets no stand-in reply, the refusal of an ``audio-revision`` other than 3 or 10, and a
port B index of 16 or more that is dropped and logged instead of reaching a
register below it.
