.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-running-ip20:

Running the Indigo
==================

The ``indigo`` machine builds one IP20 board with one R4000 processor (``-cpu
R4000``, the default; ``-cpu R3000A`` builds the IP12 board, described on
:doc:`running-ip12`), main memory and the :term:`PROM` image the user supplies,
taken as ``-bios`` (:doc:`ip20`). It models the memory controller, INT2 and its
timer, the first HPC1 with its serial controllers, real-time clock, SCSI
controller and Ethernet controller, and an optional Entry or Express graphics
board; the rest of the board is logging placeholders. The stock PROM, run by
hand, reaches its monitor and the standalone shell from a CD-ROM
(:ref:`sgi-ip20-firmware`); :test:`indigo_prom` starts it to the monitor, with
an Entry board as well on the board's screen, and nothing boots past that.
Qtests start the machine on stand-in images (:ref:`sgi-running`).

Selections
----------

.. sgi-run:: machines indigo:indigo-ip20

.. sgi-run:: facts indigo:indigo-ip20

Inputs and devices
------------------

.. sgi-run:: inputs indigo:indigo-ip20

The machine refuses to start without ``-bios``, and refuses an image that
is not 524288 bytes.

``emu-id``, ``serial`` and ``hostid`` are accepted as on the other machines
and kept without effect. ``mac`` is the Ethernet controller's station
address: it is written to the serial EEPROM, where the PROM reads it, and the
host id derives from it (:ref:`sgi-ip20-identity`, :ref:`sgi-ip20-nvram`).

Start the PROM
--------------

With the PROM image ``ip20prom.bin``::

    qemu-system-mips64 -M indigo -bios ip20prom.bin \
        -display none -serial none -monitor none

The catalogue lists the board's two serial connectors as lines:
``serial-1``, the console, and ``serial-2``, a second port. A launch backs
them with ``-serial chardev:serial_1`` and ``-serial chardev:serial_2``,
in that order, and with ``-serial none`` the PROM prints nowhere.

The PROM times its speed loop against instruction counting, so a launch from
the catalogue also passes ``-icount shift=5,align=on,sleep=on -rtc clock=vm``,
which holds the guest's time to the wall clock; ``-icount shift=5,sleep=off``
is the fast opt-out (:ref:`sgi-ip20-clock`).

Disks and a CD-ROM go on the SCSI controller's bus, ``scsi.0``. The PROM
boots an IRIX 4.0.5 CD-ROM only with 512-byte blocks::

    -drive file=disk.img,format=raw,if=none,id=d1 \
    -device scsi-hd,bus=scsi.0,scsi-id=1,drive=d1 \
    -drive file=irix.iso,format=raw,if=none,id=cd,readonly=on \
    -device scsi-cd,bus=scsi.0,scsi-id=4,drive=cd,logical_block_size=512,physical_block_size=512

``-device sgi-lg1`` fits an Entry graphics board (:doc:`hardware/lg1`),
``-device sgi-gr2`` an Express board (:doc:`hardware/gr2`), and
``-nic user,model=seeq8003`` gives the Ethernet controller a network.

To keep the serial EEPROM in a file, create it with
``qemu-sgi-machine-init`` and bind it as ``nvram0``. The file is the EEPROM:
what the PROM programs into it stays for the next start
(:ref:`sgi-ip20-nvram`)::

    qemu-sgi-machine-init --machine indigo state
    qemu-system-mips64 -M indigo,nvram0=nvram0 -bios ip20prom.bin \
        -blockdev driver=file,filename=state/nvram0.raw,node-name=nvram0 \
        -display none -serial none -monitor none
