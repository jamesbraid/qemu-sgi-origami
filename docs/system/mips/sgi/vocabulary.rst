.. SPDX-License-Identifier: BSD-3-Clause

.. _sgi-model-vocabulary:

Machine model vocabulary
========================

The SGI machine catalogue, ``query-sgi-machines`` and the ``-M`` options
use these words with one meaning each.

Machine type
  The ``-M`` name, such as ``origin350`` or ``tezro``: one product in one
  chassis. Its size, processors and boards are options.

Module type
  A brick or chassis that a machine is assembled from, such as ``c-brick``
  or ``origin300-module`` (:ref:`sgi-composition`).

Topology
  The wiring a machine is built with: its chassis or bricks, node boards,
  cabling and I/O. ``-smp``, ``processor=`` and ``modules`` decide it, and
  QEMU's messages name it after its build record.

Record
  The build record (``SGIModelTopology``) a machine is wired from. A machine
  that is one fixed unit has one record for each board or processor it was
  sold with, such as ``tezro-ip53``. A larger machine's is assembled when it
  is created and named after the machine type. Records stay inside QEMU:
  ``query-sgi-machines`` and ``check-sgi-machine`` say what a launch may
  choose and must supply.

Board
  The node board every node of a record carries, named by its :term:`IP number`
  in lower case (``ip53``, ``ip59``). A record builds one board on every
  node, and the processor chosen decides which. The board is not the platform
  generation (``generation``: :term:`SN0`, :term:`SN1`, IP30 or IP32) and not
  the node-board identity record below.

Interface board
  A board the processor count chooses, not the caller: the Tezro's
  one-processor and two/four-processor interface boards. ``-smp`` picks
  among a machine's records for one board by the CPU totals each
  accepts, so those totals never overlap.

Variant
  In a model composition, one of the records a composition builds: a
  board, an interface board, or both. It is authoring structure; the
  catalogue shows the record's board and CPU totals instead. The O2's
  ``variant=`` machine option is unrelated.

Node-board identity
  The name, part number and revision an L1 reports for a node, chosen by
  the number of processors fitted (``IP59_4CPU``, ``IP59_2CPU``). It is
  catalogue data of a board, keyed by processor count; the catalogue
  member is ``node-boards``.

Processor
  One fitted processor option: part, clock, secondary cache and the
  reset-mode word the board supplies. Its id names part, clock and cache
  (``r16000-1000mhz-16mb``). The generator holds every R16000 id to one
  processor; the other parts' ids carry no such rule, and the Fuel's and
  the Origin 300's 500 MHz R14000 share ``r14000-500mhz-2mb`` with
  different PRId revisions. ``-cpu`` names only the part.

Runtime profile
  The IP53-family facts a build record carries in ``ip53-runtime``: its :term:`PIC`
  compatibility profile, the L1 compatibility mode and its node-board
  identities. It applies to IP53 and IP59 boards alike.

Configuration
  One machine as ``check-sgi-machine`` returns it: the processors on each
  node board, the processor module, the memory and, for a machine of
  modules, the modules and cables.
