.. SPDX-License-Identifier: BSD-3-Clause

.. _altix3000:

Altix 3000
==========

The Altix 3000 is the SHub 1 generation above the Altix 350: bricks joined by
NUMAlink. This page records the catalogue entry the model input compiles to for
the smallest of them, the Altix 3300. The shipped catalogue does not list it:
the model input marks the target ``planned``, and the catalogue lists only what
the tree builds. The change that adds the ``altix3000`` machine moves the entry
into the catalogue.

.. _altix3300-catalogue:

Altix 3300 catalogue entry
--------------------------

The product is ``altix3000``, the machine type, as ``origin3000`` serves the
Origin 3200, 3400 and 3800 topologies. Its one topology, ``altix3300``, is the
machine default, and its one offering is ``altix3300.2-2`` with the machine
option ``altix3000,topology=altix3300,nodes=2``.

The topology is one C-brick and one IX-brick. The C-brick has two SHub 1 nodes,
two processors and 2 GiB each, and one L1. The IX-brick carries the IO9 base I/O
card, with its IOC4, ISP12160 and BCM5701, behind a PIC crossbar.

- That the 3300's node chip is a SHub 1 is *inferred*. So is that the SHub 1
  PROM image's board name, ``IP41``, names the 3300's own board, which is why
  the catalogue's assembly is ``ip41``.
- The two nodes are joined by an internal NUMAlink 4 link on NI0 of both. That
  NI0 is the in-brick port is *inferred* from the L1 firmware's handling of
  several SHubs in one brick and the guide's one external NUMAlink connector per
  node (007-4579-001 printed page 105, *established*). The external connectors
  are not cabled.
- The IX-brick is dual-ported: XIO 10 joins node 0's XIO to the middle PIC's
  port A and XIO 11 joins node 1's to port B, and the catalogue records both
  cables. That is *established* for the PX-brick, whose back panel is the only
  drawing, and *inferred* for the IX-brick.
- One L1 serves the C-brick, which the guide lists as one L1 for each C-brick
  (007-4579-001 printed page 33, *established*). That the L1 code serves several
  SHubs in a brick is a *software expectation* of the L1 firmware. The
  catalogue carries no brick type for it.
- The PROM is the Altix 350's. That the 3300 runs it is *inferred*.
- Memory is 2 GiB for each node, an *approximation* as for the Altix 350. The
  processor is the Madison at 1.6 GHz, also an *approximation* for the 3300.

Only one C-brick is offered. A 3300 of two or three C-bricks has no routers, and
how its C-bricks are cabled to each other is *unknown*, as are which node links
join and which C-brick XIO connectors the IX-brick reaches.
