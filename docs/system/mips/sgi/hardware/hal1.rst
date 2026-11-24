.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-hal1:

===============================
HAL1: audio gate array
===============================

Used in :ref:`sgi-ip20`, behind the DSP on the R4000 Indigo system board.

.. seealso::

   Platform pages: :ref:`sgi-ip20`. Related parts: :doc:`hpc1`, which holds
   the DSP and its memory.

.. note::

   The reverse-engineering notes this page follows are at chips
   ``b39b7aae``, ``d8ac1059``, ``5d33f908`` and ``3a43be34``. No
   specification, schematic or datasheet of the part is
   held and nothing was measured on a board, so the page holds no
   *established* fact. QEMU does not model the part.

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
per chips ``platforms/ip20/audio.md``). The notes
also record facts from published source for the registers the PROM never
touches, the interrupt block and the receive path; this page leaves those out,
and what they would settle is *unknown*. The DSP program is decoded against
Motorola's DSP56001 user's manual in the notes.

.. _sgi-hal1-identity:

Identity and placement
======================

The array has no address on the processor's or the GIO bus. The DSP reaches
it through the 15 general-purpose pins of its port B, and the processor only
loads a DSP program, starts the DSP and reads what the program leaves in the
DSP memory (*software expectation*, the notes' decoding of the PROM's DSP
program table at :src:`ip20-prom-4.0.5` address ``0xbfc43360``, and
:doc:`hpc1`). A port B word carries the data byte in bits 7 to 0 and the
register index in bits 11 to 8. A read takes bit 13 low. A write stores the
word three times with bit 14 set, clear and set again (*software expectation*,
same table).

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
audio shows revision 10, and one of an R3000 Indigo shows 3 (*observed*:
Usenet posts named in the notes at chips ``d2a8efaa``). Which board revisions
return which value is *unknown*. The array's other registers, and any meaning
for the bytes above, are *unknown* here.

Model limits
============

- The model has no HAL1. The revision the PROM reads comes from the HPC1's DSP
  memory, where the model writes 10 when the DSP is released
  (:ref:`sgi-hpc1-dsp`, *approximation*).
- The sample path, the converters, the sample clock and the digital interface
  are not modelled and the machine makes no sound.
- What the microcode IRIX loads into the DSP does with the array is
  *unknown*: no part of it was run.

Tests
=====

``tests/qtest/sgi-hpc1-dsp-test.c`` checks the revision byte the model
leaves in the DSP memory (:doc:`hpc1`).
