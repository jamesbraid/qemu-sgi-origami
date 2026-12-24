.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-running-ip32:

Running the O2
==============

The ``o2`` machine builds one IP32 board with one processor, the MACE
I/O, the GBE display and two onboard SCSI controllers (:doc:`ip32`). It
starts the boot :term:`PROM` image the user supplies. The ``o2plus``
machine is the same board with the O2+'s R12000.

No qtest or functional test in this tree boots a guest on the O2; the one
stock PROM run is a functional test that needs the image, and qtests cover
its registers and its refusals (:ref:`sgi-running`). IRIX boots were run by
hand (:ref:`sgi-ip32-model-boots`).

Configure QEMU with ``--enable-rust`` to include the O2 machine. The MACE
identity device requires Rust support.

Selections
----------

.. sgi-run:: machines o2

.. sgi-run:: machines o2plus

.. sgi-run:: facts o2

.. sgi-run:: facts o2plus

``o2plus`` takes ``-cpu R12000``, whose properties :ref:`sgi-ip32-o2plus`
describes.

Inputs and devices
------------------

.. sgi-run:: inputs o2

.. sgi-run:: inputs o2plus

The machine needs a boot PROM, the 512 KiB image, from ``-bios``,
``rom-image`` or a bound ``node0-flash`` store. The flash part's protection
and lock states and the password-clear input have defaults
(:ref:`sgi-ip32-firmware`).

The identity chip is built from ``emu-id``, ``serial``, ``hostid`` and
``mac`` (:ref:`sgi-ip32-system-serial`), so it needs no input of its own.
``emu-id=42`` is an arbitrary example.

Start the PROM
--------------

With the PROM image ``ip32prom.bin`` and a SCSI disk on the first
onboard controller, ``aic0.0``::

    qemu-system-mips64 -M o2,emu-id=42 -bios ip32prom.bin \
        -m 1G -drive if=none,id=d0,file=disk.img,format=raw \
        -device scsi-hd,bus=aic0.0,scsi-id=1,drive=d0 \
        -display none -serial stdio -monitor none

A CD-ROM goes on either controller, for example
``-device scsi-cd,bus=aic1.0,scsi-id=3,drive=cd0``, and each controller
takes several devices (:ref:`sgi-ip32-storage`).

The console is the first ``-serial``, MACE serial port A.

Graphics
--------

The GBE display is part of the board. It binds to a QEMU console, so a
display backend such as ``-display gtk`` shows it; there is no head to
choose (:doc:`hardware/gbe`).
