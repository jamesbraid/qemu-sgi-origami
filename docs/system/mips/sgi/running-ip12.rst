.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-running-ip12:

Running the R3000 Indigo
========================

The ``indigo`` machine with ``-cpu R3000A`` builds one IP12 board with one
R3000A processor, main memory and the :term:`PROM` image the user supplies,
taken as ``-bios`` (:doc:`ip12`). It models the PIC1, INT2 and its timer, the
first HPC1 with its serial controllers, real-time clock, SCSI controller and
Ethernet controller, and the audio block, which runs the DSP program the PROM
loads and reports the gate array's revision (3, or 10 with ``aud1=on``, which
only this board takes: without ``-cpu R3000A`` the machine builds the IP20
board and refuses it; :ref:`sgi-ip12-audio`); the rest of the board is logging
placeholders, and an Entry or an Express graphics board can be fitted. The
stock PROM reaches its menu and :term:`Command Monitor` on the first serial
line (:ref:`sgi-ip12-firmware`). Qtests start the machine on stand-in images
(:ref:`sgi-running`).

Selections
----------

The catalogue selects this board as ``-M indigo,topology=indigo-ip12`` with
``-cpu R3000A``. ``-M indigo -cpu R3000A`` builds the same machine, and a
``topology=`` that disagrees with ``-cpu`` is refused.

.. sgi-run:: machines indigo:indigo-ip12

.. sgi-run:: facts indigo:indigo-ip12

Inputs and devices
------------------

.. sgi-run:: inputs indigo:indigo-ip12

The machine refuses to start without ``-bios``, and refuses an image that
is not 262144 bytes.

``emu-id``, ``serial`` and ``hostid`` are accepted as on the other machines
and kept without effect. ``mac`` is the Ethernet controller's station
address: it is written to the serial EEPROM, where the PROM reads it, and the
host id derives from it. IRIX 5.3 takes only an address that starts with
08:00:69 or 00:00:1d and otherwise prints "bad ethernet address" and leaves the
interface down (:ref:`sgi-ip12-eaddr`), so give ``mac=`` in one of those blocks
or keep the default.

Start the PROM
--------------

There is no ready-made launch recipe for this machine yet, so start it
directly. With the PROM image ``ip12prom.bin``, the console on the terminal::

    qemu-system-mips64 -M indigo -cpu R3000A -bios ip12prom.bin \
        -icount shift=5,align=on,sleep=on -rtc clock=vm \
        -display none -serial stdio -monitor none

The PROM times its speed loop against instruction counting, so the launch
passes ``-icount shift=5,align=on,sleep=on``, the catalogue's default, which
holds the guest's time to the wall clock; without counting it stops at a
division by zero (:ref:`sgi-ip12-clock`). The catalogue lists the board's two
serial connectors as lines: ``serial-1``, the console, and ``serial-2``, a
second port. The first ``-serial`` backs the console, and with ``-serial none``
the PROM prints nowhere.

With no graphics board the PROM prints on the first serial line, and a blank
EEPROM makes it report that it cannot open its graphics console; ``setenv
console d`` at the ``>>`` prompt, stored in the ``nvram0`` file, stops that
(:ref:`sgi-ip12-firmware`). With no disk it reports a failed SCSI test and
waits for a key before its menu.

An Entry board, ``-device sgi-lg1`` (``slot=head-0`` or ``slot=head-1`` picks
the head), gives the PROM its graphics console: the message goes away and the
PROM draws on the board's display, which ``screendump`` over QMP reads. With
``console=g`` the PROM waits at "Press any key to continue" for a key from the
machine's keyboard, which sends the host's keys (``input-send-event`` over QMP
sends them too; :ref:`sgi-ip12-keyboard`). Set ``console d`` first, as above, to
get the menu on the serial line with the board fitted (:ref:`sgi-ip12-gio`).

An Express board, ``-device sgi-gr2`` (``product=`` picks the ``xs24``, ``xz``,
``elan`` or ``xs`` board), fills the graphics window and takes no Entry board.
The stock PROM passes its graphics diagnostic with it and draws its
diagnostics on the board's display, where it waits for a key from the machine's
keyboard; set ``console d`` as above to get the menu on the serial line
(:ref:`sgi-ip12-firmware`).

Disks and a CD-ROM go on the SCSI controller's bus, ``scsi.0``. The PROM
reads a CD-ROM only with 512-byte blocks::

    -drive file=disk.img,format=raw,if=none,id=d1 \
    -device scsi-hd,bus=scsi.0,scsi-id=1,drive=d1 \
    -drive file=irix.iso,format=raw,if=none,id=cd,readonly=on \
    -device scsi-cd,bus=scsi.0,scsi-id=4,drive=cd,logical_block_size=512,physical_block_size=512

``-nic user,model=seeq8003`` gives the Ethernet controller a network.

For example, with an Express board::

    qemu-system-mips64 -M indigo -cpu R3000A -bios ip12prom.bin \
        -icount shift=5,align=on,sleep=on -rtc clock=vm \
        -device sgi-gr2,product=xs24 -display none -serial stdio -monitor none
