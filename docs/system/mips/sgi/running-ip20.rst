.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-running-ip20:

Running the Indigo
==================

The ``indigo`` machine builds one IP20 board with one R4000 processor,
main memory and the :term:`PROM` image the user supplies, taken as ``-bios``
(:doc:`ip20`). Every other chip of the board is a logging placeholder, so
the PROM runs only until it first needs one. No test starts the
stock PROM; a qtest starts the machine on a stand-in image and checks the
memory map (:ref:`sgi-running`).

Selections
----------

.. sgi-run:: machines indigo

.. sgi-run:: facts indigo

Inputs and devices
------------------

.. sgi-run:: inputs indigo

The machine refuses to start without ``-bios``, and refuses an image that
is not 524288 bytes.

``emu-id``, ``serial``, ``hostid`` and ``mac`` are accepted as on the other
machines and kept without effect (:ref:`sgi-ip20-identity`).

Start the PROM
--------------

With the PROM image ``ip20prom.bin``::

    qemu-system-mips64 -M indigo -bios ip20prom.bin \
        -display none -serial none -monitor none

The catalogue names a console line, ``scc_a``, for the serial controller.
The machine has no serial controller, so no ``-serial`` is read and the PROM
prints nowhere.
