.. SPDX-License-Identifier: BSD-3-Clause

=====================================
QEMU SGI machine state creation tool
=====================================

Synopsis
--------

**qemu-sgi-machine-init** **--machine** *OPTIONS* [**--population** *SPLIT*] [**--boot-prom** *FILE*] [**--io-prom** *FILE*] [**--prom-variable** *NAME=VALUE*]... [**--skip-fsync**] *DIR*

**qemu-sgi-machine-init** **--machine help**

**qemu-sgi-machine-init** **--print-prom-variables** *FILE*

Description
-----------

:program:`qemu-sgi-machine-init` creates the writable state of a new SGI
machine: its node boot flash, its BASEIO or GIGAchannel I/O PROM flash,
its Timekeeper NVRAM with the clock record beside it, and each module
system controller's configuration NVRAM. It writes one raw
file per store into the new directory *DIR*, each named for the store and
exactly the size the machine requires.

The stores, their sizes and what each starts from come from the machine
catalogue compiled into QEMU, the same document ``query-sgi-machines``
returns. The tool resolves *OPTIONS* with the code the machine uses for
``-M`` and builds each store's contents with the code the machine uses when
it is started with no files. A machine started on the result therefore
reads the same flash as one started unbacked on the same images, apart from
the Origin 300 environment records described under `Initial contents`_.

Every node of a machine gets the same boot PROM.

Options
-------

.. program:: qemu-sgi-machine-init

.. option:: -M OPTIONS, --machine OPTIONS

  The machine selection, exactly as ``--machine help`` lists it, for
  example ``origin2000,topology=origin2000-deskside,nodes=2``. A selection
  the machine would accept in another spelling is refused with the
  catalogue's own spelling, so that one machine has one name. ``help``
  lists every selection.

.. option:: -p SPLIT, --population SPLIT

  The processors fitted on each node, in node order and colon-separated,
  as ``-M population=`` takes them: ``2`` or ``4`` for one Origin 300,
  ``4:2`` for a pair. Counts are plain decimal numbers. It must be one that
  the catalogue offers for the selection's topology and node count, though
  ``--machine`` names only the first of them, and defaults to that first
  one, the population the machine runs without ``-smp``. Only Origin 300
  flash depends on it, so a machine run with a different processor count
  needs state created for that count.

.. option:: -b FILE, --boot-prom FILE

  The node boot PROM image. IP27, IP30 and IP35 images may be raw or SGI's
  version-6 single-segment container, uncompressed or gzip. An IP35 image
  must decode to exactly the PROM size the machine's ``-bios`` requires.
  An O2 image is the flash array's 524288 bytes as the machine's
  ``rom-image`` reads them, never decoded. An Altix 350 image is the
  6 MiB firmware as its ``-bios`` reads it, never decoded.

.. option:: -i FILE, --io-prom FILE

  The BASEIO or GIGAchannel I/O PROM image. It is stored as supplied,
  container included, because that is the form the IP27 PROM reads from
  the part.

.. option:: -e NAME=VALUE, --prom-variable NAME=VALUE

  Set a PROM variable in an Altix 350 or O2 flash, for example
  ``NoACPIIO=1`` or ``console=d``. It may be given more than once.
  An Altix 350 stores its variables in the order given, a name at most 14
  bytes and a value at most 47. An O2 flash holds one environment record,
  which the tool rewrites: the record's variables, or the PROM's defaults if
  the image has none, with each variable replaced in place or added last. An
  O2 name is letters, digits and ``_``, a value printable ASCII, and the
  variables together must fit the record's 940 bytes, which an image whose
  record already holds more is refused for too. A selection whose
  flash holds no PROM variables refuses the option; only ``altix350``,
  ``o2`` and ``o2plus`` take it.

.. option:: --skip-fsync

  Do not flush the files or directories to disk. The contents and the
  rename into place are unchanged, but a crash or power loss right after
  the tool exits can leave *DIR* with missing or partial files. Meant for
  throwaway directories, such as tests', where waiting for the disk
  dominates the run time. Without it every file and directory is flushed.

.. option:: --print-prom-variables FILE

  Print the PROM variables held by the O2 flash file *FILE*, one
  ``NAME=VALUE`` per line in record order, and create nothing. It takes no
  other option. A record the PROM would discard (a failed checksum or
  length) prints nothing. A file that is not 524288 bytes or holds no
  environment record is refused. It reads the record layout the
  ``--prom-variable`` writer uses, so a launcher need not carry a second
  copy.

.. option:: -h, --help

  Print a summary of the options.

.. option:: -V, --version

  Print the version.

A selection requires each image its catalogue entry marks required, and
refuses one it does not read.

Initial contents
----------------

Each store starts from one of these:

``boot-prom``
  IP27 node flash holds the PROM image over a default template, with the
  product's machine type and flash read and write cycle counts written into
  the image's configuration block. IP35 node flash holds the image in its
  first PROM position and the blank-media label in its second, with the mode
  word and clock of the processor the selection fits. Octane boot flash
  holds the image followed by erased bytes. The O2's flash array is the
  image, with its PROM environment record rewritten when
  ``--prom-variable`` is given (the O2 machine page's *PROM environment*
  section). An Altix 350's 8 MiB flash holds the 6 MiB firmware at
  ``0x200000``, a variable header and the ``--prom-variable`` records
  below it, and erased bytes elsewhere; the layout is in the Altix 350
  machine page's *PROM flash* section.

  An Origin 300 node's flash also holds an active ``Disable`` environment
  record for each processor slot its population leaves empty: ``DisableB``
  and ``DisableD`` for two processors in slots A and C, none for four. The
  PROM writes the same records itself, but only after power-cycling the
  module three times for each empty slot. The records are an
  initialization approximation rather than a factory image, and an
  unbacked machine, whose flash cannot be written, does not have them.

``io-prom``
  The I/O PROM file as supplied, followed by erased bytes.

``ip27-nvram``
  The image an IOC3 Timekeeper on an IP27-family machine installs when it
  has no backing: zeroes, with IRIX's leap-cycle record for the current
  month and the PROM environment checksum over the result. The month is
  taken from the host clock in UTC, as the Timekeeper takes it under the
  default ``-rtc``.

``controller-nvram``
  A module system controller's 2048-byte configuration NVRAM as the
  controller leaves it after its first power-up: zeroes, then at 0x700
  the validity marker ``0x37``, the password ``none``, the configuration
  byte, the module number and the clock-select byte at 0x70b. The Origin
  200 build writes configuration ``0x02``, module 0 and clock ``0x78``;
  the Origin 2000 build writes configuration 0 and the module number the
  topology selects for that module, and the store keeps 0 at 0x70b.

``kona-flash``
  An InfiniteReality pipe's 524288-byte flash EEPROM as a new pipe's
  model starts it: zeroes, apart from the big-endian header state word 2
  at 0x7ff1c, which the PROM requires before it accepts the pipe. A
  combination ircombine stores later goes at 0x20000.

``zero``
  Zero-filled. A selected system Timekeeper, as Origin 300 and Fuel fit,
  and Octane's and the O2's NVRAM and every clock record start this way,
  and so does the O2's flash state record, which the machine takes as a
  flash nothing has programmed.

Creating the directory
----------------------

*DIR* must not exist; an existing directory, file or symbolic link,
dangling or not, is refused and left untouched. The stores are written and
flushed in a private directory created beside *DIR*, which is then renamed
to *DIR* without replacing anything. If any step fails, the private
directory and every file in it are removed, so a failure leaves nothing at
*DIR* or beside it. Every image is read and checked before the first file
is written.

The new directory keeps the owner-only mode of the private directory it
was created as. A launcher that runs QEMU as a different user must change
it.

On hosts without ``renameat2()`` and ``RENAME_NOREPLACE``, the final rename
checks that *DIR* is absent and then renames, which another process
creating *DIR* at the same moment can race.

Once *DIR* is in place, a failure to flush its parent directory is reported
as a warning, and the tool still exits 0, because *DIR* is complete.

Using the result
----------------

Attach each file as a block node named for its store and bind it through
the machine property of the same name::

  qemu-sgi-machine-init --machine origin2000,topology=origin2000-deskside,nodes=2 \
      --boot-prom ip27prom.img --io-prom io6prom.img vm0

  qemu-system-mips64 \
      -M origin2000,topology=origin2000-deskside,nodes=2,node0-flash=node0-flash,node1-flash=node1-flash,io0-flash=io0-flash,nvram0=nvram0,nvram0-clock=nvram0-clock,module0-nvram=module0-nvram \
      -blockdev driver=raw,node-name=node0-flash,file.driver=file,file.filename=vm0/node0-flash.raw \
      -blockdev driver=raw,node-name=node1-flash,file.driver=file,file.filename=vm0/node1-flash.raw \
      -blockdev driver=raw,node-name=io0-flash,file.driver=file,file.filename=vm0/io0-flash.raw \
      -blockdev driver=raw,node-name=nvram0,file.driver=file,file.filename=vm0/nvram0.raw \
      -blockdev driver=raw,node-name=nvram0-clock,file.driver=file,file.filename=vm0/nvram0-clock.raw \
      -blockdev driver=raw,node-name=module0-nvram,file.driver=file,file.filename=vm0/module0-nvram.raw \
      -smp 4 -m 512M

A launcher can build this command line from the ``storage`` list of the
machine's ``query-sgi-machines`` entry. No ``-bios`` is needed: every
machine boots from its bound node flash.

Exit status
-----------

0 when *DIR* was created or the selections were listed, 1 on any error.
