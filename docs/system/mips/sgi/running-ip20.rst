.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-running-ip20:

Running the Indigo
==================

The ``indigo-r4000`` machine builds one IP20 board with one R4000 processor,
main memory and the :term:`PROM` image the user supplies, taken as ``-bios``
(:doc:`ip20`). Every other chip of the board is a logging placeholder, so
the PROM runs only until it first needs one. No test starts the
stock PROM; a qtest starts the machine on a stand-in image and checks the
memory map (:ref:`sgi-running`).

Selections
----------

.. sgi-run:: machines indigo-r4000

.. sgi-run:: facts indigo-r4000

Inputs and devices
------------------

.. sgi-run:: inputs indigo-r4000

The machine refuses to start without ``-bios``, and refuses an image that
is not 524288 bytes.

``emu-id``, ``serial``, ``hostid`` and ``mac`` are accepted as on the other
machines and kept without effect (:ref:`sgi-ip20-identity`).

Start the PROM
--------------

With the PROM image ``ip20prom.bin``::

    qemu-system-mips64 -M indigo-r4000 -bios ip20prom.bin \
        -display none -serial none -monitor none

The catalogue lists the board's two serial connectors as lines:
``serial-1``, the console, and ``serial-2``, a second port. A launch backs
them with ``-serial chardev:serial_1`` and ``-serial chardev:serial_2``,
in that order, and with ``-serial none`` the PROM prints nowhere.

To keep the serial EEPROM in a file, create it with
``qemu-sgi-machine-init`` and bind it as ``nvram0``
(:ref:`sgi-ip20-nvram`)::

    qemu-sgi-machine-init --machine indigo-r4000 state
    qemu-system-mips64 -M indigo-r4000,nvram0=nvram0 -bios ip20prom.bin \
        -blockdev driver=file,filename=state/nvram0.raw,node-name=nvram0 \
        -display none -serial none -monitor none
